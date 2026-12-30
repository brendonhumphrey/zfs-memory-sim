/*
 * ZFS-like loads for the macOS SPL allocator.
 *
 * A cut-down ARC holds blocks made of the objects ZFS would allocate for them:
 * a header, plus either page-sized ABD chunks (file data) or one linear zio
 * buffer (small blocks and metadata).  Threads read blocks in, ZFS's own
 * arc_reclaim_thread() decides how large the ARC may be (sim/arc_real.c), and
 * other threads add transaction-group bursts, vnode storms and outside memory
 * demand.
 *
 * Every buffer is stamped when allocated and checked when freed, so two
 * owners of the same memory are caught.
 */
#include <getopt.h>
#include <unistd.h>
#include <sys/kmem_impl.h>
#include <sys/seg_kmem.h>
#include "sim.h"

extern uint64_t spl_frag_max_walk, spl_frag_walk_cnt, spl_frag_walked_out;
extern uint64_t spl_vba_slowpath, spl_vba_fastpath;
extern uint64_t spl_bucket_non_pow2_allocs;
extern uint64_t kmem_free_to_slab_when_fragmented;

enum { OP_CHUNK, OP_ZIO, OP_SMALL, OP_VMEM, NCLASS };
static const char *class_name[NCLASS] = { "abd_chunk", "zio_buf", "small",
    "vmem" };

typedef struct worker {
	uint64_t rng;
	hist_t alloc[NCLASS], free[NCLASS];
	uint64_t ops, blocks, fails;
	const char *role;
	int64_t live;		/* object bytes: negative if others' freed */
	int64_t freed;		/* bytes of blocks it let go */
} worker_t;

#ifdef HAVE_REAP_INTERVAL
extern uint64_t kmem_reap_interval_ms, kmem_depot_reap_bytes;
#endif
#ifdef HAVE_RELEASE_PRESSURE
extern uint64_t spl_abd_release_pressure;
#endif
extern kern_return_t mach_vm_pressure_level_monitor(boolean_t, unsigned *);

#define	MAX_WORKERS	64
static worker_t *workers[MAX_WORKERS];
static _Atomic int n_workers;
static _Atomic int stopping, measuring;
static uint64_t seed = 1;

static uint64_t
rnd(worker_t *w)
{
	w->rng ^= w->rng << 13;
	w->rng ^= w->rng >> 7;
	w->rng ^= w->rng << 17;
	return (w->rng);
}

static worker_t *
worker_new(void)
{
	int i = n_workers++;
	worker_t *w = calloc(1, sizeof (*w));

	if (i >= MAX_WORKERS)
		panic("too many workers");
	w->rng = seed * 0x9e3779b97f4a7c15ULL + (i + 1) * 0xbf58476d1ce4e5b9ULL;
	workers[i] = w;
	return (w);
}

/* ---- the caches, named as ZFS names them so they get its VA classes ---- */
static kmem_cache_t *c_chunk, *c_hdr, *c_zio, *c_dirty, *c_znode, *c_dnode;
static kmem_cache_t *c_dbuf, *c_sa;
static const size_t zio_sizes[] = { 512, 1024, 2048, 4096, 8192, 16384,
    32768, 65536, 131072 };
#define	NZIO	(sizeof (zio_sizes) / sizeof (zio_sizes[0]))
static kmem_cache_t *c_ziobuf[NZIO];

/* As the kext reports them in kstat.unix.kmem_cache, on macOS 15 on Intel. */
enum { SZ_HDR = 240, SZ_ZIO = 1216, SZ_DIRTY = 384, SZ_ZNODE = 1856,
    SZ_DNODE = 808, SZ_DBUF = 288, SZ_SA = 216 };

static void
caches_create(void)
{
	char n[32];

#define	MK(v, name, sz)	\
	v = kmem_cache_create(name, sz, 0, NULL, NULL, NULL, NULL, NULL, 0)
	c_chunk = kmem_cache_create("abd_chunk", PAGE_SIZE, 0, NULL, NULL,
	    NULL, NULL, abd_arena, KMC_NODEBUG);
	MK(c_hdr, "arc_buf_hdr_t_full", SZ_HDR);
	MK(c_zio, "zio_cache", SZ_ZIO);
	MK(c_dirty, "dbuf_dirty_record_t", SZ_DIRTY);
	MK(c_znode, "zfs_znode_cache", SZ_ZNODE);
	MK(c_dnode, "dnode_t", SZ_DNODE);
	MK(c_dbuf, "dmu_buf_impl_t", SZ_DBUF);
	MK(c_sa, "sa_cache", SZ_SA);
	for (int i = 0; i < NZIO; i++) {
		snprintf(n, sizeof (n), "zio_buf_comb_%zu", zio_sizes[i]);
		c_ziobuf[i] = kmem_cache_create(n, zio_sizes[i],
		    MIN(zio_sizes[i], PAGE_SIZE), NULL, NULL, NULL, NULL, NULL,
		    0);
	}
}

static void
caches_destroy(void)
{
	kmem_cache_t *all[] = { c_chunk, c_hdr, c_zio, c_dirty, c_znode,
	    c_dnode, c_dbuf, c_sa };

	for (int i = 0; i < 8; i++)
		kmem_cache_destroy(all[i]);
	for (int i = 0; i < NZIO; i++)
		kmem_cache_destroy(c_ziobuf[i]);
}

/*
 * Where the caches' memory is: in slabs overall, free inside those slabs, and
 * parked in the depot's full magazines.  Read without locks, so approximate.
 */
typedef struct where { uint64_t slabs, slab_free, depot; } where_t;
static void
caches_where(where_t *wh)
{
	kmem_cache_t *all[8 + NZIO] = { c_chunk, c_hdr, c_zio, c_dirty,
	    c_znode, c_dnode, c_dbuf, c_sa };

	memcpy(all + 8, c_ziobuf, sizeof (c_ziobuf));
	for (int i = 0; i < 8 + NZIO; i++) {
		kmem_cache_t *cp = all[i];
		uint64_t sz = cp->cache_bufsize;

		wh->slabs += cp->cache_buftotal * sz;
		wh->slab_free += cp->cache_bufslab * sz;
		wh->depot += cp->cache_full.ml_total *
		    cp->cache_magtype->mt_magsize * sz;
	}
}

/* ---- checked, timed allocation ---- */
#define	STAMP(p, sz)	((uint64_t)(uintptr_t)(p) * 0x9e3779b97f4a7c15ULL ^ (sz))

static void *
xalloc(worker_t *w, kmem_cache_t *c, size_t sz, int cl, int flag)
{
	uint64_t t = now_ns();
	uint64_t *p = kmem_cache_alloc(c, flag);

	t = now_ns() - t;
	if (measuring)
		hist_add(&w->alloc[cl], t);
	w->ops++;
	if (p == NULL) {
		w->fails++;
		return (NULL);
	}
	w->live += sz;
	p[0] = STAMP(p, sz);
	p[sz / 8 - 1] = STAMP(p, sz) + 1;
	return (p);
}

static void
xfree(worker_t *w, kmem_cache_t *c, void *v, size_t sz, int cl)
{
	uint64_t *p = v, t;

	if (p[0] != STAMP(p, sz) || p[sz / 8 - 1] != STAMP(p, sz) + 1)
		panic("CORRUPTION: %s %p was written by someone else",
		    class_name[cl], v);
	w->live -= sz;
	p[0] = p[sz / 8 - 1] = 0;
	t = now_ns();
	kmem_cache_free(c, v);
	t = now_ns() - t;
	if (measuring)
		hist_add(&w->free[cl], t);
	w->ops++;
}

/* ---- the small ARC ---- */
typedef struct block {
	struct block *next;
	void *hdr;
	uint32_t size;		/* payload bytes */
	int8_t zio;		/* index into zio_sizes, or -1 for chunks */
	int8_t rewritten;	/* in the file that copy writes again (-E) */
	void *data[];		/* chunks, or the one zio buffer */
} block_t;

#define	SHARDS	16
static struct shard {
	pthread_mutex_t lock;
	block_t *head, **tail;	/* oldest first */
	uint64_t bytes;
} shards[SHARDS];
static int64_t arc_full;
static int old_arc;		/* -O: the first version's stand-in */
static _Atomic uint64_t reclaim_passes, arc_shrinks;

static block_t *
block_new(worker_t *w, uint32_t size, int zio)
{
	int n = zio >= 0 ? 1 : (int)howmany(size, PAGE_SIZE);
	block_t *b = malloc(sizeof (*b) + n * sizeof (void *));

	if (!old_arc)
		arc_sim_get(size);
	arc_size += size;

	b->size = size;
	b->zio = (int8_t)zio;
	b->rewritten = 0;
	b->hdr = xalloc(w, c_hdr, SZ_HDR, OP_SMALL, KM_SLEEP);
	if (zio >= 0)
		b->data[0] = xalloc(w, c_ziobuf[zio], zio_sizes[zio], OP_ZIO,
		    KM_SLEEP);
	else
		for (int i = 0; i < n; i++)
			b->data[i] = xalloc(w, c_chunk, PAGE_SIZE, OP_CHUNK,
			    KM_SLEEP);
	w->blocks++;
	return (b);
}

static void
block_free(worker_t *w, block_t *b)
{
	if (b->zio >= 0)
		xfree(w, c_ziobuf[b->zio], b->data[0], zio_sizes[b->zio],
		    OP_ZIO);
	else
		for (int i = 0; i < howmany(b->size, PAGE_SIZE); i++)
			xfree(w, c_chunk, b->data[i], PAGE_SIZE, OP_CHUNK);
	xfree(w, c_hdr, b->hdr, SZ_HDR, OP_SMALL);
	arc_size -= b->size;
	w->freed += b->size;
	free(b);
}

static void
arc_insert(worker_t *w, block_t *b)
{
	struct shard *s = &shards[rnd(w) % SHARDS];

	b->next = NULL;
	pthread_mutex_lock(&s->lock);
	*s->tail = b;
	s->tail = &b->next;
	pthread_mutex_unlock(&s->lock);
}

/* One block in keep_one_in gets a second chance, so old blocks linger. */
static unsigned keep_one_in = 8;
static int
arc_evict_one(worker_t *w)
{
	for (int try = 0; try < SHARDS * 2; try++) {
		struct shard *s = &shards[rnd(w) % SHARDS];
		block_t *b;

		pthread_mutex_lock(&s->lock);
		if ((b = s->head) != NULL && (s->head = b->next) == NULL)
			s->tail = &s->head;
		pthread_mutex_unlock(&s->lock);
		if (b == NULL)
			continue;
		if (keep_one_in != 0 && rnd(w) % keep_one_in == 0) {
			arc_insert(w, b);
			continue;
		}
		block_free(w, b);
		if (old_arc)
			arc_evictions++;
		return (1);
	}
	return (0);
}

/* For the real ARC code: the evict thread's work, and arc_kmem_reap_soon(). */
uint64_t
load_evict_one(void)
{
	static worker_t *w;
	int64_t before;

	if (w == NULL) {
		w = worker_new();
		w->role = "evict";
	}
	before = w->freed;
	return (arc_evict_one(w) ? w->freed - before : 0);
}

void
load_reap_caches(void)
{
	kmem_cache_reap_now(c_chunk);
	kmem_cache_reap_now(c_hdr);
	for (int i = 0; i < NZIO; i++)
		kmem_cache_reap_now(c_ziobuf[i]);
}

/* The first version's idea of arc_reclaim_thread(), to repeat its results. */
static unsigned arc_pass_ms = 500;
static void *
reclaim_main(void *unused)
{
	worker_t *w = worker_new();
	sim_role = w->role = "reclaim";

	(void) unused;
	while (!stopping) {
		int64_t p = spl_free_manual_pressure_wrapper();
		int64_t avail = spl_free_wrapper();

		spl_free_set_pressure(0);
		reclaim_passes++;
		if (p > 0 || avail < 0) {
			/* As much as the real thread's to_free. */
			int64_t cut = MAX((int64_t)(arc_c >> 7) - MIN(avail, 0), p);
			arc_c = MAX((int64_t)arc_c - cut, (int64_t)arc_c_min);
			arc_shrinks++;
			arc_no_grow = 1;
			if (!kmem_cache_reap_active())
				kmem_reap();
		} else {
			arc_no_grow = spl_should_arc_no_grow();
			if (!arc_no_grow)
				arc_c = arc_c + (arc_c >> 7);
		}
		arc_c = MIN(arc_c, arc_c_max);
		while (arc_size > (int64_t)arc_c && !stopping && arc_evict_one(w))
			;
		IOSleep(arc_pass_ms);
	}
	return (NULL);
}

/* ---- the loads ---- */
static unsigned meta_pct = 30;
static _Atomic int mix;		/* which metadata sizes dominate */

/* Block sizes: small and compressed blocks, 16K metadata, 128K file data. */
static block_t *
random_block(worker_t *w)
{
	if (rnd(w) % 100 < meta_pct) {
		unsigned r = rnd(w) % 10;
		static const int8_t main_size[4] = { 5, 4, 5, 3 };
		int z = r < 6 ? main_size[mix & 3] : (int)(rnd(w) % 6);
		return (block_new(w, (uint32_t)zio_sizes[z], z));
	}
	return (block_new(w, (uint32_t)((1 + rnd(w) % 8) * 16384), -1));
}

static void *
reader_main(void *unused)
{
	worker_t *w = worker_new();
	sim_role = w->role = "reader";

	(void) unused;
	while (!stopping) {
		/* A read holds a zio and a linear buffer for a moment. */
		int z = (int)(rnd(w) % NZIO);
		void *zio = xalloc(w, c_zio, SZ_ZIO, OP_SMALL, KM_SLEEP);
		void *tmp = xalloc(w, c_ziobuf[z], zio_sizes[z], OP_ZIO,
		    KM_SLEEP);

		arc_insert(w, random_block(w));
		xfree(w, c_ziobuf[z], tmp, zio_sizes[z], OP_ZIO);
		xfree(w, c_zio, zio, SZ_ZIO, OP_SMALL);
		/* Readers evict too when the ARC is over its target. */
		for (int i = 0; old_arc && arc_size > (int64_t)arc_c && i < 4; i++)
			if (!arc_evict_one(w))
				break;
	}
	return (NULL);
}

/* Dirty data builds up, then a whole transaction group is freed at once. */
static uint64_t txg_bytes = 64ULL << 20;
static void *
txg_main(void *unused)
{
	worker_t *w = worker_new();
	sim_role = w->role = "txg";
	size_t max = txg_bytes / 4096 + 1;
	struct { void *buf, *dr; int z; } *d = calloc(max, sizeof (*d));

	(void) unused;
	while (!stopping) {
		size_t n = 0;
		for (uint64_t got = 0; got < txg_bytes && n < max; n++) {
			d[n].z = 3 + (int)(rnd(w) % 6);
			d[n].dr = xalloc(w, c_dirty, SZ_DIRTY, OP_SMALL, KM_SLEEP);
			d[n].buf = xalloc(w, c_ziobuf[d[n].z],
			    zio_sizes[d[n].z], OP_ZIO, KM_SLEEP);
			got += zio_sizes[d[n].z];
		}
		IOSleep(50);
		while (n-- > 0) {
			xfree(w, c_ziobuf[d[n].z], d[n].buf,
			    zio_sizes[d[n].z], OP_ZIO);
			xfree(w, c_dirty, d[n].dr, SZ_DIRTY, OP_SMALL);
		}
		IOSleep(50);
	}
	free(d);
	return (NULL);
}

/* find(1) over a big tree: many vnodes appear, then most go, at random. */
static unsigned vnode_count = 40000;
static void *
vnode_main(void *unused)
{
	worker_t *w = worker_new();
	sim_role = w->role = "vnode";
	static const size_t sz[4] = { SZ_ZNODE, SZ_DNODE, SZ_DBUF, SZ_SA };
	kmem_cache_t *c[4] = { c_znode, c_dnode, c_dbuf, c_sa };
	void *(*v)[4] = calloc(vnode_count, sizeof (*v));

	(void) unused;
	while (!stopping) {
		for (unsigned i = 0; i < vnode_count && !stopping; i++)
			for (int j = 0; j < 4; j++)
				if (v[i][j] == NULL)
					v[i][j] = xalloc(w, c[j], sz[j],
					    OP_SMALL, KM_SLEEP);
		for (unsigned i = 0; i < vnode_count; i++) {
			if (v[i][0] == NULL || rnd(w) % 20 == 0)
				continue;
			for (int j = 0; j < 4; j++) {
				xfree(w, c[j], v[i][j], sz[j], OP_SMALL);
				v[i][j] = NULL;
			}
		}
		IOSleep(20);
	}
	for (unsigned i = 0; i < vnode_count; i++)
		for (int j = 0; j < 4 && v[i][0] != NULL; j++)
			xfree(w, c[j], v[i][j], sz[j], OP_SMALL);
	free(v);
	return (NULL);
}

/* An app that takes most of the free memory for a while, then lets go. */
static void *
pressure_main(void *unused)
{
	(void) unused;
	while (!stopping) {
		sim_other_bytes = sim.ram / 2;
		for (int i = 0; i < 20 && !stopping; i++)
			IOSleep(50);
		for (int i = 0; i < 20 && !stopping; i++) {
			uint64_t mine = sim_mem.shared + sim_mem.private_;
			/* Leave 1/64 of RAM, whatever the allocator holds. */
			sim_other_bytes = sim.ram - sim.ram / 64 -
			    MIN(mine, sim.ram / 2);
			IOSleep(50);
		}
	}
	sim_other_bytes = 0;
	return (NULL);
}

/*
 * The ARC is flushed to a quarter and refilled over and over, with a new
 * mix of block sizes each time: a pool export, a big delete, or a change of
 * workload.  Survivors are scattered, so they pin the spans around them.
 */
static unsigned swing_ms = 1000;
static void *
swing_main(void *unused)
{
	(void) unused;
	while (!stopping) {
		IOSleep(swing_ms / 2);
		if (old_arc)
			arc_c_max = arc_full / 4;
		else
			arc_sim_set_max(arc_full / 4);
		IOSleep(swing_ms / 4);
		/* arc_kmem_reap_now() */
		for (int i = 0; i < NZIO; i++)
			kmem_cache_reap_now(c_ziobuf[i]);
		kmem_cache_reap_now(c_chunk);
		kmem_cache_reap_now(c_hdr);
		IOSleep(swing_ms / 4);
		mix++;
		arc_c_max = arc_full;
		if (old_arc)
			arc_c = arc_full;
	}
	return (NULL);
}

/*
 * One squeeze: when measuring starts, another program takes a fixed amount,
 * leaving 1/64 of RAM free.  Pressure lasts until the allocator has given
 * back 3/64 of RAM, so the time to relief says how well the signal works.
 */
#define	SQ_STEPS	1200		/* 25 ms each */
static uint32_t sq_held[SQ_STEPS], sq_arc[SQ_STEPS];
static int sq_n, sq_relief = -1;
static unsigned hungry_mib;
static int hungry_ms = -1;
static uint64_t st_ops[MAX_WORKERS], st_last[MAX_WORKERS], st_max[MAX_WORKERS];
/* A program that wants more than there is, and takes pages as they come free. */
static void *
hungry_main(void *unused)
{
	uint64_t t0;
	while (!measuring && !stopping) IOSleep(1);
	while (sim_other_bytes == 0 && !stopping) IOSleep(1);
	t0 = now_ns();
	uint64_t want = sim_other_bytes + ((uint64_t)hungry_mib << 20);
	while (!stopping) {
		uint64_t u = sim_mem.shared + sim_mem.private_ + sim_other_bytes, lim = sim.ram - sim.ram / 256;
		if (u < lim && sim_other_bytes < want) sim_other_bytes += MIN(lim - u, want - sim_other_bytes);
		if (sim_other_bytes >= want && hungry_ms < 0) hungry_ms = (now_ns() - t0) / 1000000;
		IODelay(200);
		usleep(100);
	}
	sim_other_bytes = 0;
	return (NULL);
}
/* Which layer holds the memory at this moment. */
static void
layers(const char *when)
{
	where_t wh = { 0 };
	int64_t o = 0;
	const char *n[] = { "bucket_heap", "heap", "abd_cache", "abd_subpage_cache" };
	char nm[32];
	arena_info_t a;
	uint64_t bfree = 0, btot = 0;
	caches_where(&wh);
	for (int i = 0; i < n_workers; i++) o += workers[i]->live;
	printf("LAYERS %s arc %llu live %lld depot %llu slabfree %llu slabs %llu |", when,
	    arc_size >> 20, o >> 20, wh.depot >> 20, wh.slab_free >> 20, wh.slabs >> 20);
	for (int i = 0; i < 4; i++)
		if (sim_arena_info(n[i], &a))
			printf(" %s free %llu/%llu", n[i], (a.total - a.inuse) >> 20, a.total >> 20);
	for (int i = 12; i <= 24; i++) {
		snprintf(nm, 32, "bucket_%llu", 1ULL << i);
		if (sim_arena_info(nm, &a)) { bfree += a.total - a.inuse; btot += a.total; }
	}
	printf(" buckets free %llu/%llu | xnu shared %llu private %llu\n", bfree >> 20, btot >> 20,
	    sim_mem.shared >> 20, sim_mem.private_ >> 20);
}
static void *
squeeze_main(void *unused)
{
	(void) unused;
	while (!measuring && !stopping)
		IOSleep(1);
	trace_passes = trace_low = trace_cancel = trace_just_alloced = 0;
	trace_equilibrium = trace_reserve = trace_lots_free = 0;
	layers("start");
	sim_other_bytes = sim.ram - sim.ram / 64 -
	    (sim_mem.shared + sim_mem.private_);
	while (!stopping && sq_n < SQ_STEPS) {
		uint64_t h = sim_mem.shared + sim_mem.private_;
		unsigned level;

		sq_held[sq_n] = (uint32_t)(h >> 20);
		sq_arc[sq_n] = (uint32_t)(arc_size >> 20);
		(void) mach_vm_pressure_level_monitor(0, &level);
		if (level == 0 && sq_relief < 0)
			sq_relief = sq_n * 25;
		sq_n++;
		for (int i = 0; i < n_workers; i++) {
			uint64_t now = now_ns();
			if (workers[i]->ops != st_ops[i] || st_last[i] == 0) { st_ops[i] = workers[i]->ops; st_last[i] = now; }
			else if (now - st_last[i] > st_max[i]) st_max[i] = now - st_last[i];
		}
		if (sq_n == 80 || sq_n == 320 || sq_n == 640) layers(sq_n == 80 ? "2s" : sq_n == 320 ? "8s" : "16s");
		IOSleep(25);
	}
	sim_other_bytes = 0;
	return (NULL);
}

static void
squeeze_report(const char *label)
{
	static const int at[] = { 0, 1000, 2000, 4000, 8000 };

	printf("HUNGRY want %u MiB got_after_ms %d stalls_ms", hungry_mib, hungry_ms);
	for (int i = 0; i < n_workers; i++) printf(" %s %llu", workers[i]->role, st_max[i] / 1000000);
	printf("\n");
	sim_block_report();
	printf("SQUEEZE %s seed %llu relief_ms %d held", label, seed,
	    sq_relief);
	for (int i = 0; i < 5; i++)
		if (at[i] / 25 < sq_n)
			printf(" %u", sq_held[at[i] / 25]);
	printf(" arc");
	for (int i = 0; i < 5; i++)
		if (at[i] / 25 < sq_n)
			printf(" %u", sq_arc[at[i] / 25]);
	if (sq_n > 0)
		printf(" end %u/%u", sq_held[sq_n - 1], sq_arc[sq_n - 1]);
	printf(" low %llu cancelled %llu (just_alloced %llu equilibrium %llu "
	    "reserve %llu lots_free %llu)\n", trace_low, trace_cancel,
	    trace_just_alloced, trace_equilibrium, trace_reserve,
	    trace_lots_free);
}

/*
 * Not ZFS-like: a worst case for vmem alone.  Threads call the bucket heap
 * directly, without kmem's caches, with random sizes and random lifetimes, so
 * its free lists get long.  Half the slots die young and half linger.
 */
extern vmem_t *spl_heap_arena;
static unsigned frag_slots = 20000;
static void *
frag_main(void *unused)
{
	worker_t *w = worker_new();
	struct { uint64_t *p; size_t sz; } *v = calloc(frag_slots, sizeof (*v));

	(void) unused;
	while (!stopping) {
		unsigned i = rnd(w) % frag_slots;
		uint64_t t;

		if (i < frag_slots / 2 && rnd(w) % 16 != 0)
			i = frag_slots / 2 + i % (frag_slots / 64);
		if (v[i].p != NULL) {
			if (v[i].p[0] != STAMP(v[i].p, v[i].sz))
				panic("CORRUPTION: vmem segment %p",
				    (void *)v[i].p);
			v[i].p[0] = 0;
			t = now_ns();
			vmem_free_impl(spl_heap_arena, v[i].p, v[i].sz);
			t = now_ns() - t;
			if (measuring)
				hist_add(&w->free[OP_VMEM], t);
			v[i].p = NULL;
		} else {
			v[i].sz = (1 + rnd(w) % 16) * 4096;
			t = now_ns();
			v[i].p = vmem_alloc_impl(spl_heap_arena, v[i].sz,
			    VM_SLEEP);
			t = now_ns() - t;
			if (measuring)
				hist_add(&w->alloc[OP_VMEM], t);
			if (v[i].p == NULL)
				w->fails++;
			else
				v[i].p[0] = STAMP(v[i].p, v[i].sz);
		}
		w->ops++;
	}
	for (unsigned i = 0; i < frag_slots; i++)
		if (v[i].p != NULL)
			vmem_free_impl(spl_heap_arena, v[i].p, v[i].sz);
	free(v);
	return (NULL);
}

/*
 * freeze and copy: the VM tests, vm/guest/hang.sh and copy.sh, in miniature.
 * Files are read and written at a steady rate, dirty data waits for a
 * transaction group, and all of the Mac's memory is modelled (sim/xnu_vm.c).
 */
static unsigned copy_mibs = 150;
static int copy_threads;

/*
 * -E: besides the copying, one file is written, truncated and written again,
 * so the ARC loses all it had of it at once.  Without this the ARC is never
 * well under its target, and arc_reduce_target_size(), which starts from the
 * lower of the two, takes only what it's asked for.  The writer waits for its
 * truncation, and how long the ARC takes to refill decides how often a request
 * to shrink finds it low.
 */
static unsigned rewrite_mib, rewrite_mibs;	/* its length and rate */
static double rewrite_wait_s;
static unsigned rewrites;

static void
file_truncate(worker_t *w)
{
	for (int i = 0; i < SHARDS; i++) {
		struct shard *s = &shards[i];
		block_t *gone = NULL, *b, **p;

		pthread_mutex_lock(&s->lock);
		for (p = &s->head; (b = *p) != NULL; ) {
			if (b->rewritten) {
				*p = b->next;
				b->next = gone;
				gone = b;
			} else {
				p = &b->next;
			}
		}
		s->tail = p;
		pthread_mutex_unlock(&s->lock);
		while ((b = gone) != NULL) {
			gone = b->next;
			block_free(w, b);
		}
	}
	rewrites++;
}

static void *
rewrite_main(void *unused)
{
	worker_t *w = worker_new();
	sim_role = w->role = "rewrite";

	(void) unused;
	while (!stopping) {
		uint64_t t0 = now_ns(), bytes = 0;

		while (!stopping && bytes < (uint64_t)rewrite_mib << 20) {
			if (bytes >= (now_ns() - t0) / 1e9 *
			    rewrite_mibs * 1048576) {
				IOSleep(2);
				continue;
			}
			block_t *b = block_new(w, 131072, -1);
			bytes += b->size;
			b->rewritten = 1;
			arc_insert(w, b);
		}
		file_truncate(w);
		for (t0 = now_ns(); !stopping &&
		    now_ns() - t0 < rewrite_wait_s * 1e9; )
			IOSleep(5);
	}
	return (NULL);
}

static void *
copy_main(void *unused)
{
	worker_t *w = worker_new();
	sim_role = w->role = "copy";
	uint64_t t0 = now_ns(), bytes = 0;

	(void) unused;
	while (!stopping) {
		/* What's due by now at this thread's share of the rate. */
		uint64_t due = (now_ns() - t0) / 1000 *
		    ((uint64_t)copy_mibs << 20) / 1000000 / copy_threads;
		if (bytes >= due) {
			IOSleep(2);
			continue;
		}
		/* Held up for long: don't try to catch up. */
		if (due - bytes > 16 << 20)
			t0 += (due - bytes - (16 << 20)) * 1000000 /
			    ((uint64_t)copy_mibs << 20) * copy_threads * 1000;
		int z = (int)(rnd(w) % NZIO);
		void *zio = xalloc(w, c_zio, SZ_ZIO, OP_SMALL, KM_SLEEP);
		void *tmp = xalloc(w, c_ziobuf[z], zio_sizes[z], OP_ZIO,
		    KM_SLEEP);
		block_t *b = random_block(w);
		bytes += b->size;
		arc_insert(w, b);
		xfree(w, c_ziobuf[z], tmp, zio_sizes[z], OP_ZIO);
		xfree(w, c_zio, zio, SZ_ZIO, OP_SMALL);
	}
	return (NULL);
}

/*
 * Dirty data at half the rate, or at that of -E's file, freed when its
 * transaction group is written.
 */
static void *
dirty_main(void *unused)
{
	worker_t *w = worker_new();
	sim_role = w->role = "dirty";
	struct dirty { void *buf, *dr; int z; } *d[2];
	size_t n[2] = { 0, 0 }, max;
	uint64_t rate = rewrite_mib != 0 ? (uint64_t)rewrite_mibs << 20 :
	    (uint64_t)copy_mibs << 19;
	int g = 0;

	(void) unused;
	max = rate * 12 / 4096;
	for (int i = 0; i < 2; i++)
		d[i] = calloc(max, sizeof (struct dirty));
	while (!stopping) {
		/* One group fills for up to 5 s while the last one is written. */
		uint64_t t0 = now_ns(), got = 0, el;
		size_t old = n[!g];
		while (!stopping && (el = now_ns() - t0) < 5000000000ULL &&
		    got < arc_sim_all_memory() / 10) {
			while (n[g] < max && got < el / 1000 *
			    rate / 1000000) {
				struct dirty *e = &d[g][n[g]++];
				e->z = 5 + (int)(rnd(w) % 4);
				e->dr = xalloc(w, c_dirty, SZ_DIRTY, OP_SMALL,
				    KM_SLEEP);
				e->buf = xalloc(w, c_ziobuf[e->z],
				    zio_sizes[e->z], OP_ZIO, KM_SLEEP);
				got += zio_sizes[e->z];
			}
			size_t keep = el >= 4000000000ULL ? 0 :
			    old - (size_t)(old * (el / 4e9));
			while (n[!g] > keep) {
				struct dirty *e = &d[!g][--n[!g]];
				xfree(w, c_ziobuf[e->z], e->buf,
				    zio_sizes[e->z], OP_ZIO);
				xfree(w, c_dirty, e->dr, SZ_DIRTY, OP_SMALL);
			}
			IOSleep(5);
		}
		while (n[!g] > 0) {
			struct dirty *e = &d[!g][--n[!g]];
			xfree(w, c_ziobuf[e->z], e->buf, zio_sizes[e->z],
			    OP_ZIO);
			xfree(w, c_dirty, e->dr, SZ_DIRTY, OP_SMALL);
		}
		g = !g;
	}
	for (g = 0; g < 2; g++) {
		while (n[g] > 0) {
			struct dirty *e = &d[g][--n[g]];
			xfree(w, c_ziobuf[e->z], e->buf, zio_sizes[e->z],
			    OP_ZIO);
			xfree(w, c_dirty, e->dr, SZ_DIRTY, OP_SMALL);
		}
		free(d[g]);
	}
	return (NULL);
}

/* A line of CSV each quarter second, and the figures the VM runs give. */
static const char *series;
static void
watch(int secs, int hogs)
{
	xnu_vm_sample_t s;
	FILE *f = series != NULL ? fopen(series, "w") : NULL;
	double t0 = xnu_vm_time(), arc_hi = 0, arc_lo = 1e9, arc_sum = 0;
	double held_sum = 0, held_hi = 0, under = -1, late = 0, over2;
	double arc_before = arc_size / 1048576.0, held_before = 0;
	int n = 0, n_late = 0, raised = 0, dumps = 0;
	double tail[24] = { 0 };

	if (series != NULL && f == NULL)
		panic("can't write %s", series);
	if (f != NULL)
		fprintf(f, "t,arc,target,held,free,file,apps,hog,pool,swapped,"
		    "wanted,level,spl_free,no_grow\n");
	if (hogs)
		xnu_vm_hog(hogs);
	for (; xnu_vm_time() - t0 < secs; n++) {
		xnu_vm_sample(&s);
		double arc = arc_size / 1048576.0, t = s.t - t0;
		if (n == 0)
			held_before = s.held;
		if (f != NULL)
			fprintf(f, "%.2f,%.0f,%.0f,%.0f,%.1f,%.0f,%.0f,%.0f,"
			    "%.0f,%.0f,%u,%u,%.0f,%d\n", t, arc, arc_c / 1048576.0,
			    s.held, s.free, s.file, s.apps, s.hog, s.pool,
			    s.swapped, s.wanted, s.level,
			    spl_free_wrapper() / 1048576.0, arc_no_grow);
		arc_sum += arc;
		held_sum += s.held;
		arc_hi = MAX(arc_hi, arc);
		arc_lo = MIN(arc_lo, arc);
		held_hi = MAX(held_hi, s.held);
		raised += s.level > 0;
		if (under < 0 && s.held < 1200)
			under = t;
		if (t >= 25) {
			late += s.held;
			n_late++;
		}
		/* A collapse: under half of what it was 6 s ago or since. */
		double was = 0;
		for (int i = 0; i < 24; i++)
			was = MAX(was, tail[i]);
		tail[n % 24] = arc;
		if (was > 400 && arc < was / 2) {
			dumps++;
			for (int i = 0; i < 24; i++)
				tail[i] = 0;
		}
		IOSleep(250);
	}
	if (f != NULL)
		fclose(f);
	double gap = xnu_vm_gaps(t0, &over2);
	printf("VM before: arc %.0f held %.0f | arc mean %.0f min %.0f max "
	    "%.0f | held mean %.0f max %.0f\n", arc_before, held_before,
	    arc_sum / n, arc_lo, arc_hi, held_sum / n, held_hi);
	printf("VM held under 1200 MiB after %.1f s, %.0f MiB from 25 s on | "
	    "longest gap %.1f s, %.1f s in gaps over 2 | raised level %.1f s "
	    "of %d | ARC collapses %d | rounds %u\n", under,
	    n_late ? late / n_late : 0, gap, over2, raised / 4.0, secs, dumps,
	    (unsigned)xnu_vm_rounds);
	printf("VM swapped %.0f MiB; ZFS and others waited for pages %llu "
	    "times, %.1f s in all\n", s.swapped,
	    (unsigned long long)xnu_vm_waits, xnu_vm_wait_ns / 1e9);
#ifdef HAVE_REAP_INTERVAL
	printf("VM reaped %llu MiB from the depots since the start, every "
	    "%llu ms\n", kmem_depot_reap_bytes >> 20, kmem_reap_interval_ms);
#endif
	if (rewrite_mib != 0)
		printf("VM one file truncated and written again %u times\n",
		    rewrites);
}

/*
 * files: mac/load.sh, which runs on a real pool, in miniature: 6 GiB of files
 * written, read back, 30,000 small ones made, and all of it deleted.  The
 * rates and the wait before the ARC lets go are a Mac mini's with a USB SSD
 * (results/mac/plain1).  Takes about 85 s; -t is ignored.
 */
enum { F_WRITE, F_READ, F_SMALL, F_DELETE, F_IDLE, F_END };
static const struct { const char *name; double secs, mibs; } phases[] = {
	{ "write", 18.8, 327 }, { "read", 16.5, 373 }, { "small", 4.4, 0 },
	{ "delete", 4.0, 0 }, { "idle", 40, 0 } };
static _Atomic int files_phase = -1;
static _Atomic uint64_t files_done;
static _Atomic uint64_t files_t0;
#define	SMALL_FILES	30000

/*
 * ZFS keeps the blocks it's using in linear buffers as well as in the ARC's
 * chunks, and counts both in the ARC's size: the dbuf cache, 1/32 of the
 * ARC's target, and while writing, dirty data.  That settles where the delay
 * in dmu_tx_delay() slows the writers to the drive's speed:
 *	delay = zfs_delay_scale * (dirty - 60% of max) / (max - dirty)
 */
static struct { void *buf; int z; } lin[65536];
static unsigned lin_head, lin_tail;
static uint64_t lin_bytes;
static pthread_mutex_t lin_lock = PTHREAD_MUTEX_INITIALIZER;

static uint64_t
linear_limit(void)
{
	double max = arc_c_max / 10.0, tx, k;

	if (files_phase != F_WRITE)
		return (arc_c / 32);
	tx = 1e9 * 131072 / (phases[F_WRITE].mibs * 1048576);
	k = tx / 500000;			/* zfs_delay_scale */
	return (arc_c / 32 + (uint64_t)((0.6 * max + k * max) / (1 + k)));
}

/* Drops the oldest until they fit in limit. */
static void
linear_trim(worker_t *w, uint64_t limit)
{
	for (;;) {
		void *b;
		int z;

		pthread_mutex_lock(&lin_lock);
		if (lin_bytes <= limit || lin_head == lin_tail) {
			pthread_mutex_unlock(&lin_lock);
			return;
		}
		b = lin[lin_head % 65536].buf;
		z = lin[lin_head++ % 65536].z;
		lin_bytes -= zio_sizes[z];
		pthread_mutex_unlock(&lin_lock);
		xfree(w, c_ziobuf[z], b, zio_sizes[z], OP_ZIO);
		arc_size -= zio_sizes[z];
	}
}

static void
linear_add(worker_t *w, size_t size)
{
	int z = 0;
	void *b;

	while (zio_sizes[z] < size)
		z++;
	arc_sim_get(zio_sizes[z]);
	arc_size += zio_sizes[z];
	b = xalloc(w, c_ziobuf[z], zio_sizes[z], OP_ZIO, KM_SLEEP);
	pthread_mutex_lock(&lin_lock);
	if (lin_tail - lin_head >= 65536)
		panic("too many linear buffers");
	lin[lin_tail % 65536].buf = b;
	lin[lin_tail++ % 65536].z = z;
	lin_bytes += zio_sizes[z];
	pthread_mutex_unlock(&lin_lock);
	linear_trim(w, linear_limit());
}
extern uint64_t spl_abd_data_throttles, spl_abd_data_throttle_timeouts;

static void *
files_main(void *unused)
{
	worker_t *w = worker_new();
	sim_role = w->role = "files";
	int p;

	(void) unused;
	while ((p = files_phase) <= F_READ && !stopping) {
		if (p < 0 || files_done >= 6144ULL << 20 || files_done >=
		    (now_ns() - files_t0) / 1e9 * phases[p].mibs * 1048576) {
			IOSleep(1);
			continue;
		}
		files_done += 131072;
		void *zio = xalloc(w, c_zio, SZ_ZIO, OP_SMALL, KM_SLEEP);
		linear_add(w, 131072);
		arc_insert(w, block_new(w, 131072, -1));
		xfree(w, c_zio, zio, SZ_ZIO, OP_SMALL);
	}
	return (NULL);
}

static void *
small_main(void *unused)
{
	static struct { void *z, *d, *b, *s; } v[SMALL_FILES];
	worker_t *w = worker_new();
	sim_role = w->role = "small";

	(void) unused;
	while (files_phase < F_SMALL && !stopping)
		IOSleep(5);
	for (int i = 0; i < SMALL_FILES && !stopping; i++) {
		v[i].z = xalloc(w, c_znode, SZ_ZNODE, OP_SMALL, KM_SLEEP);
		v[i].d = xalloc(w, c_dnode, SZ_DNODE, OP_SMALL, KM_SLEEP);
		v[i].b = xalloc(w, c_dbuf, SZ_DBUF, OP_SMALL, KM_SLEEP);
		v[i].s = xalloc(w, c_sa, SZ_SA, OP_SMALL, KM_SLEEP);
		linear_add(w, 1024 * (1 + i % 32));
		arc_insert(w, block_new(w, 1024 * (1 + i % 32), -1));
		if (i % 30 == 29)
			IOSleep(3);
	}
	while (files_phase < F_DELETE && !stopping)
		IOSleep(5);
	for (int i = 0; i < SMALL_FILES; i++) {
		if (v[i].z == NULL)
			continue;
		xfree(w, c_znode, v[i].z, SZ_ZNODE, OP_SMALL);
		xfree(w, c_dnode, v[i].d, SZ_DNODE, OP_SMALL);
		xfree(w, c_dbuf, v[i].b, SZ_DBUF, OP_SMALL);
		xfree(w, c_sa, v[i].s, SZ_SA, OP_SMALL);
	}
	/* The files' blocks go when the deletion is synced. */
	while (files_phase < F_IDLE && !stopping)
		IOSleep(5);
	keep_one_in = 0;
	linear_trim(w, 0);
	while (arc_size > 0 && arc_evict_one(w))
		;
	return (NULL);
}

static void
files_run(void)
{
	FILE *f = series != NULL ? fopen(series, "w") : NULL;
	double start = now_ns() / 1e9, drained = -1;

	if (series != NULL && f == NULL)
		panic("can't write %s", series);
	if (f != NULL)
		fprintf(f, "t,phase,arc,target,held,shared,private,depot,"
		    "slab_free,spl_free,timeouts\n");
	printf("FILES phase       s  ARC max held max held end held-ARC "
	    "XNU allocs  frees timeouts\n");
	for (int p = 0; p < F_END; p++) {
		double arc_hi = 0, held_hi = 0, held = 0, gap = 0, t;
		uint64_t a = sim_mem.allocs, fr = sim_mem.frees;
		uint64_t to = spl_abd_data_throttle_timeouts;
		int n = 0;

		files_done = 0;
		files_t0 = now_ns();
		files_phase = p;
		do {
			where_t wh = { 0 };
			double arc = arc_size / 1048576.0;
			held = (sim_mem.shared + sim_mem.private_) / 1048576.0;
			t = (now_ns() - files_t0) / 1e9;
			caches_where(&wh);
			if (f != NULL)
				fprintf(f, "%.2f,%s,%.0f,%.0f,%.0f,%.0f,%.0f,"
				    "%.0f,%.0f,%.0f,%llu\n",
				    now_ns() / 1e9 - start, phases[p].name, arc,
				    arc_c / 1048576.0, held,
				    sim_mem.shared / 1048576.0,
				    sim_mem.private_ / 1048576.0,
				    wh.depot / 1048576.0,
				    wh.slab_free / 1048576.0,
				    spl_free_wrapper() / 1048576.0,
				    spl_abd_data_throttle_timeouts);
			arc_hi = MAX(arc_hi, arc);
			held_hi = MAX(held_hi, held);
			gap += held - arc;
			n++;
			if (p == F_IDLE && drained < 0 && held < 1024)
				drained = t;
			IOSleep(100);
		} while (t < phases[p].secs ||
		    (p <= F_READ && files_done < 6144ULL << 20));
		printf("FILES %-8s %5.1f %8.0f %8.0f %8.0f %8.0f %10llu %6llu "
		    "%8llu\n", phases[p].name, t, arc_hi, held_hi, held,
		    gap / n, sim_mem.allocs - a, sim_mem.frees - fr,
		    spl_abd_data_throttle_timeouts - to);
	}
	printf("FILES held under 1024 MiB %.1f s after the ARC emptied\n",
	    drained);
	if (f != NULL)
		fclose(f);
}

/* ---- reporting ---- */
static void
row(const char *kind, const char *name, const hist_t *h)
{
	if (h->n == 0)
		return;
	printf("  %-6s %-14s %10llu %8llu %8llu %8llu %9llu %10llu\n", kind,
	    name, h->n, h->sum / h->n, hist_pct(h, 50), hist_pct(h, 99),
	    hist_pct(h, 99.9), h->max);
}

static hist_t *
merged(int cl, int frees)
{
	hist_t *h = calloc(1, sizeof (*h));

	for (int i = 0; i < n_workers; i++)
		hist_merge(h, frees ? &workers[i]->free[cl] :
		    &workers[i]->alloc[cl]);
	return (h);
}

static uint64_t avg_held, avg_live, avg_objs;
static where_t avg_where;
static void
report(double secs, uint64_t ops, uint64_t blocks, uint64_t walks,
    uint64_t walked_out, const sim_mem_t *m, arena_info_t heap,
    const char *csv, const char *label)
{
	hist_t *h[NCLASS][2];
	uint64_t fails = 0;

	for (int i = 0; i < n_workers; i++)
		fails += workers[i]->fails;
	printf("\n%.0f blocks/s, %.0f allocator calls/s, %llu failed\n",
	    blocks / secs, ops / secs, fails);
	printf("\n  latency, ns               count     mean      p50      p99"
	    "     p99.9        max\n");
	for (int c = 0; c < NCLASS; c++) {
		row("alloc", class_name[c], h[c][0] = merged(c, 0));
		row("free", class_name[c], h[c][1] = merged(c, 1));
	}
	printf("\n  lock hold, ns             count     mean      p50      p99"
	    "     p99.9        max\n");
	for (int i = 1; i < n_lock_stats; i++)
		if (lock_stats[i].hold.n > 1000) {
			row("", lock_stats[i].name, &lock_stats[i].hold);
			printf("         %-14s contended %llu, waited %.1f ms\n",
			    "", lock_stats[i].contended,
			    lock_stats[i].wait_ns / 1e6);
		}
	printf("\n  XNU: %llu allocs, %llu frees, %llu failed; "
	    "map lock busy %.0f%%, queued %.0f ms\n", m->allocs, m->frees,
	    m->fails, 100.0 * m->map_busy_ns / 1e9 / secs,
	    m->map_wait_ns / 1e6);
	printf("  held: shared %llu MiB, private %llu MiB, peak %llu MiB; "
	    "on average %llu MiB for %llu MiB in the ARC\n",
	    m->shared >> 20, m->private_ >> 20, m->peak >> 20,
	    avg_held >> 20, avg_live >> 20);
	printf("  average MiB: live objects %llu, idle in the depot %llu, free "
	    "inside slabs %llu, slabs in all %llu\n", avg_objs >> 20,
	    avg_where.depot >> 20, avg_where.slab_free >> 20,
	    avg_where.slabs >> 20);
	printf("  bucket_heap: %llu MiB in use of %llu, up to %llu free "
	    "segments, longest list %llu\n", heap.inuse >> 20, heap.total >> 20,
	    heap.free_segs, heap.longest_list);
	printf("  free-list steps %llu, gave up %llu; vba slow path %llu of "
	    "%llu; ARC shrinks %llu, evictions %llu\n", walks, walked_out,
	    spl_vba_slowpath, spl_vba_slowpath + spl_vba_fastpath, arc_shrinks,
	    (uint64_t)arc_evictions);

	if (csv != NULL) {
		FILE *f = fopen(csv, "a");
		lock_stat_t *bh = &lock_stats[1];	/* bucket_heap */
		int k = h[OP_VMEM][0]->n ? OP_VMEM : OP_ZIO;

		if (f == NULL)
			panic("can't write %s", csv);
		if (ftello(f) == 0)
			fprintf(f, "label,walk,seed,blocks_s,ops_s,"
			    "alloc_p99,alloc_p999,free_p99,free_p999,"
			    "heap_hold_mean,heap_hold_p99,"
			    "heap_hold_p999,heap_wait_ms,walk_steps,"
			    "xnu_allocs,xnu_frees,held_mib,live_mib,free_segs,"
			    "longest_list\n");
		fprintf(f, "%s,%llu,%llu,%.0f,%.0f,%llu,%llu,%llu,%llu,%llu,"
		    "%llu,%llu,%.2f,%llu,%llu,%llu,%llu,%llu,%llu,%llu,"
		    "%llu,%llu,%llu\n", label,
		    spl_frag_max_walk, seed, blocks / secs, ops / secs,
		    hist_pct(h[k][0], 99), hist_pct(h[k][0], 99.9),
		    hist_pct(h[k][1], 99), hist_pct(h[k][1], 99.9),
		    bh->hold.n ? bh->hold.sum / bh->hold.n : 0,
		    hist_pct(&bh->hold, 99), hist_pct(&bh->hold, 99.9),
		    bh->wait_ns / 1e6, walks, m->allocs, m->frees,
		    avg_held >> 20, avg_live >> 20,
		    avg_objs >> 20, avg_where.depot >> 20,
		    avg_where.slab_free >> 20, heap.free_segs, heap.longest_list);
		fclose(f);
	}
}

static void
usage(void)
{
	fprintf(stderr,
"usage: splbench [options] [arc|txg|vnode|mixed|swing|pressure|squeeze|frag|\n"
"           freeze|copy|files]\n"
"  -t SECS   measured time (10)        -w SECS   warm-up (5)\n"
"  -j N      reader threads (4)        -s SEED   random seed (1)\n"
"  -m GIB    simulated RAM (8)         -a MIB    ARC target (from RAM)\n"
"  -W N      spl_frag_max_walk (1000)  -M PCT    metadata blocks (30)\n"
"  -k N      1 in N evictions spares the block, 0 for never (8)\n"
"  -x A,B,C,D  XNU cost, ns: alloc, alloc per page, free, free per page;\n"
"            four more for IOMallocData, else the same\n"
"  -T N      divide 15 s maintenance timers by N (15)\n"
"  -L PPM    pretend the stack is low this often (0)\n"
"  -R MS     time between ARC reclaim passes (500)\n"
"  -P        XNU raises its pressure level but never wants pages\n"
"  -B        XNU makes callers wait for free pages, as the real one does\n"
"  -H MIB    squeeze: another program wants this much more than is free\n"
"  -c FILE   append a CSV row          -l LABEL  label for it\n"
"  -O        use the first version's stand-in for the ARC's reclaim thread\n"
"freeze and copy, which model all of the Mac's memory at real speed:\n"
"  -F PCT    ZFS may use this much of RAM (0: what the fork allows)\n"
"  -A APPS[,WIRED,FILE]  MiB held by apps, wired by macOS besides ZFS, and\n"
"            in the file cache (2048,720,1000)\n"
"  -C MIBS   rate of reading (150)\n"
"  -E MIB,MIBS,SECS  also write a file this long at this rate, truncate it,\n"
"            wait, and write it again\n"
"  -N MIB,ROUNDS,SECS  freeze: what the programs take, how often (0: until\n"
"            the end) and how long they keep it (10240,0,2)\n"
#ifdef HAVE_REAP_INTERVAL
"  -I MS     kmem_reap_interval_ms (15000)\n"
#endif
#ifdef HAVE_RELEASE_PRESSURE
"  -S        abd_data_release() doesn't ask the ARC to shrink\n"
#endif
"  -G FILE   write memory's course there, four lines a second\n"
"  -v        show the allocator's own messages\n");
	exit(2);
}

int
main(int argc, char **argv)
{
	int c, secs = 10, warm = 5, readers = 4, nt = 0;
	long arc_mib = 0;
	const char *load, *csv = NULL, *label = NULL;
	pthread_t th[MAX_WORKERS];

	setvbuf(stdout, NULL, _IOLBF, 0);
	while ((c = getopt(argc, argv, "t:w:j:s:m:a:W:M:k:x:T:L:c:l:vPR:BH:OF:A:C:E:G:N:I:S")) != -1)
		switch (c) {
		case 't': secs = atoi(optarg); break;
		case 'w': warm = atoi(optarg); break;
		case 'j': readers = atoi(optarg); break;
		case 's': seed = strtoull(optarg, NULL, 0); break;
		case 'm': sim.ram = strtoull(optarg, NULL, 0) << 30; break;
		case 'a': arc_mib = atol(optarg); break;
		case 'W': spl_frag_max_walk = strtoull(optarg, NULL, 0); break;
		case 'M': meta_pct = atoi(optarg); break;
		case 'k': keep_one_in = atoi(optarg); break;
		case 'x':
			c = sscanf(optarg, "%llu,%llu,%llu,%llu,%llu,%llu,"
			    "%llu,%llu", &sim.cost[0].alloc,
			    &sim.cost[0].alloc_page, &sim.cost[0].free,
			    &sim.cost[0].free_page, &sim.cost[1].alloc,
			    &sim.cost[1].alloc_page, &sim.cost[1].free,
			    &sim.cost[1].free_page);
			if (c == 4)
				sim.cost[1] = sim.cost[0];
			else if (c != 8)
				usage();
			break;
		case 'T': sim.timer_speedup = atoi(optarg); break;
		case 'L': sim.lowstack_ppm = atoi(optarg); break;
		case 'c': csv = optarg; break;
		case 'l': label = optarg; break;
		case 'R': arc_pass_ms = atoi(optarg); break;
		case 'P': sim.level_only = 1; break;
		case 'B': sim.block = 1; break;
		case 'H': hungry_mib = atoi(optarg); break;
		case 'v': sim.verbose = 1; break;
		case 'O': old_arc = 1; break;
		case 'F': sim.budget_pct = atoi(optarg); break;
		case 'A':
			if (sscanf(optarg, "%lf,%lf,%lf", &xnu_vm.apps_mib,
			    &xnu_vm.wired_mib, &xnu_vm.file_mib) < 1)
				usage();
			break;
		case 'C': copy_mibs = atoi(optarg); break;
		case 'E':
			if (sscanf(optarg, "%u,%u,%lf", &rewrite_mib,
			    &rewrite_mibs, &rewrite_wait_s) != 3 ||
			    rewrite_mibs == 0)
				usage();
			break;
		case 'G': series = optarg; break;
#ifdef HAVE_REAP_INTERVAL
		case 'I': kmem_reap_interval_ms = atoi(optarg); break;
#endif
#ifdef HAVE_RELEASE_PRESSURE
		case 'S': spl_abd_release_pressure = 0; break;
#endif
		case 'N':
			if (sscanf(optarg, "%lf,%u,%lf", &xnu_vm.hog_mib,
			    &xnu_vm.hog_rounds, &xnu_vm.hog_hold_s) != 3 ||
			    xnu_vm.hog_mib < 16)
				usage();
			break;
		default: usage();
		}
	load = optind < argc ? argv[optind] : "mixed";
	int mixed = !strcmp(load, "mixed") || !strcmp(load, "swing") ||
	    !strcmp(load, "squeeze") ||
	    !strcmp(load, "pressure");
	int files = !strcmp(load, "files");
	int vm_load = !strcmp(load, "freeze") || !strcmp(load, "copy") || files;
	if (!mixed && strcmp(load, "arc") && strcmp(load, "frag") && strcmp(load, "txg") &&
	    strcmp(load, "vnode") && !vm_load)
		usage();
	if (vm_load) {
		sim.full_vm = 1;
		sim.timer_speedup = 1;
	}
	if (secs < 1 || warm < 0 || readers < 0 || readers > 32 ||
	    sim.ram < 1ULL << 30 || seed == 0)
		usage();

	sim_start();
	printf("%s: load %s, %llu GiB RAM, walk limit %llu, seed %llu; "
	    "%llu MiB held at startup\n", getprogname(), load, sim.ram >> 30,
	    spl_frag_max_walk, seed, (sim_mem.shared + sim_mem.private_) >> 20);
	caches_create();
	sim_watch_arena_locks();

	/* As big an ARC as the maps allow with room for the other loads. */
	arc_full = arc_mib ? arc_mib << 20 : spl_total_memory / 2;
	if (old_arc) {
		arc_c = arc_c_max = arc_full;
		arc_c_min = arc_full / 8;
	}
	for (int i = 0; i < SHARDS; i++) {
		pthread_mutex_init(&shards[i].lock, NULL);
		shards[i].tail = &shards[i].head;
	}

#define	GO(fn)	pthread_create(&th[nt++], NULL, fn, NULL)
	if (vm_load) {
		xnu_vm_start(1);
		arc_sim_start(arc_mib << 20);
		copy_threads = readers;
		for (int i = 0; i < (files ? 3 : readers); i++)
			GO(files ? files_main : copy_main);
		GO(files ? small_main : dirty_main);
		if (!files)
			GO(vnode_main);
		if (!files && rewrite_mib != 0)
			GO(rewrite_main);
	} else if (old_arc) {
		GO(reclaim_main);
	} else {
		arc_sim_start(arc_full);
	}
	if (mixed || !strcmp(load, "arc"))
		for (int i = 0; i < readers; i++)
			GO(reader_main);
	if (mixed || !strcmp(load, "txg"))
		GO(txg_main);
	if (mixed || !strcmp(load, "vnode"))
		GO(vnode_main);
	if (!strcmp(load, "frag"))
		for (int i = 0; i < readers; i++)
			GO(frag_main);
	if (!strcmp(load, "swing"))
		GO(swing_main);
	if (!strcmp(load, "squeeze"))
	{	GO(squeeze_main); if (hungry_mib) GO(hungry_main); }
	if (!strcmp(load, "pressure"))
		GO(pressure_main);

	sleep(warm);
	uint64_t ops = 0, blocks = 0, walks = spl_frag_walk_cnt;
	uint64_t out = spl_frag_walked_out, t0 = now_ns();
	for (int i = 0; i < n_workers; i++) {
		ops -= workers[i]->ops;
		blocks -= workers[i]->blocks;
	}
	sim_reset_stats();
	measuring = 1;
	if (files)
		files_run();
	else if (vm_load)
		watch(secs, !strcmp(load, "freeze") ? 4 : 0);
	/* Sample memory throughout: the end of a run is one arbitrary moment. */
	where_t wh = { 0 };
	uint64_t objs = 0, held = 0, live = 0, segs = 0, longest = 0, n = 0;
	arena_info_t heap = { 0 };
	for (uint64_t end = now_ns() + (vm_load ? 1 : secs) * 1000000000ULL;
	    now_ns() < end; ) {
		IOSleep(20);
		held += sim_mem.shared + sim_mem.private_;
		live += arc_size;
		caches_where(&wh);
		int64_t o = 0;
		for (int i = 0; i < n_workers; i++)
			o += workers[i]->live;
		objs += MAX(o, 0);
		if (n++ % 25 == 0) {
			(void) sim_arena_info("bucket_heap", &heap);
			segs = MAX(segs, heap.free_segs);
			longest = MAX(longest, heap.longest_list);
		}
	}
	measuring = 0;
	heap.free_segs = segs;
	heap.longest_list = longest;
	avg_held = held / n;
	avg_live = live / n;
	avg_objs = objs / n;
	avg_where = (where_t){ wh.slabs / n, wh.slab_free / n, wh.depot / n };
	double el = (now_ns() - t0) / 1e9;
	for (int i = 0; i < n_workers; i++) {
		ops += workers[i]->ops;
		blocks += workers[i]->blocks;
	}
	walks = spl_frag_walk_cnt - walks;
	out = spl_frag_walked_out - out;
	sim_mem_t mem = sim_mem;

	stopping = 1;
	if (vm_load)
		xnu_vm_quit();
	for (int i = 0; i < nt; i++)
		pthread_join(th[i], NULL);
	sim_other_bytes = 0;
	if (!old_arc)
		arc_sim_stop();
	if (!strcmp(load, "squeeze"))
		squeeze_report(label ? label : load);
	report(el, ops, blocks, walks, out, &mem, heap, csv,
	    label ? label : load);

	worker_t *w = worker_new();
	keep_one_in = 0;
	for (int i = 0; i < 1000 && arc_size > 0; )
		if (!arc_evict_one(w))
			i++;
	caches_destroy();
	kmem_reap();
	IOSleep(200);
	sim_stop();
	extern int sim_timeouts_left(void);
	printf("  timeouts left after teardown: %d\n", sim_timeouts_left());
	printf("  after teardown XNU still counts %llu KiB\n",
	    (sim_mem.shared + sim_mem.private_) >> 10);
	return (0);
}
