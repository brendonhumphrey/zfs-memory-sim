/*
 * A small model of XNU's side: two size-limited kernel maps, each with its own
 * lock and its own cost per call and per page, and memory-pressure signals.
 * Intel's costs were measured on a Mac mini (mac/alloc.d, results/mac/cost1):
 * the CPU time of each call.  Only 64K was seen in the private map, so how its
 * cost divides between the call and the pages is assumed.  Apple silicon's are
 * placeholders.
 */
#include <sys/mman.h>
#include <sys/kmem_impl.h>
#include <sys/vmem_impl.h>
#include <sys/seg_kmem.h>
#include "sim.h"

sim_config_t sim = {
	.ram = 8ULL << 30,
#ifdef SIM_INTEL
	.cost = { { 22000, 300, 11000, 195 }, { 45000, 300, 60000, 195 } },
#else
	.cost = { { 2000, 300, 2000, 500 }, { 2000, 300, 2000, 500 } },
#endif
	.timer_speedup = 15,
};
sim_mem_t sim_mem;
_Atomic uint64_t sim_other_bytes;
uint64_t trace_passes, trace_low, trace_cancel, trace_just_alloced;
uint64_t trace_equilibrium, trace_reserve, trace_lots_free;

/* Globals that live in SPL files the harness doesn't build. */
extern uint64_t physmem;
uint64_t spl_total_memory, spl_real_total_memory;
uint64_t spl_data_private_memory, spl_data_shared_memory;
uint64_t spl_shared_mem_allocated, spl_private_mem_allocated;
unsigned int max_ncpus, boot_ncpus, num_ecores;

static pthread_mutex_t map_locks[2] = {
	PTHREAD_MUTEX_INITIALIZER, PTHREAD_MUTEX_INITIALIZER };
/* For the pools of host memory and sim_mem; never held for long. */
static pthread_mutex_t host_lock = PTHREAD_MUTEX_INITIALIZER;

/*
 * Freed blocks are kept by size and reused, so host page faults don't end up
 * in the timings.  Blocks beyond the pool limit go back to the host.
 */
struct blk { void *p; struct blk *next; };
struct pool { size_t size; struct blk *head; };
static struct pool pools[256];
static size_t pooled;
#define	POOL_MAX	(1ULL << 30)
#define	HOST_ALIGN	16384UL

static struct pool *
pool_for(size_t size)
{
	for (int i = 0; i < 256; i++) {
		if (pools[i].size == size)
			return (&pools[i]);
		if (pools[i].size == 0) {
			pools[i].size = size;
			return (&pools[i]);
		}
	}
	return (NULL);
}

static void *
host_alloc(size_t size)
{
	struct pool *pl = pool_for(size);
	void *p;

	if (pl != NULL && pl->head != NULL) {
		struct blk *b = pl->head;
		pl->head = b->next;
		p = b->p;
		free(b);
		pooled -= size;
		return (p);
	}
	/* vmem_init() asks for 16K alignment, whatever the page size. */
	size_t big = size + HOST_ALIGN;
	char *q = mmap(NULL, big, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
	if (q == MAP_FAILED) return (NULL);
	char *al = (char *)(((uintptr_t)q + HOST_ALIGN - 1) & ~(uintptr_t)(HOST_ALIGN - 1));
	if (al > q) munmap(q, al - q);
	size_t tail = big - (al - q) - size, sz4 = (size + 4095) & ~4095UL;
	tail = (q + big) - (al + sz4);
	if ((long)tail > 0) munmap(al + sz4, tail);
	return (al);
}

static void
host_free(void *p, size_t size)
{
	struct pool *pl = pool_for(size);

	if (pl != NULL && pooled + size <= POOL_MAX) {
		struct blk *b = malloc(sizeof (*b));
		b->p = p;
		b->next = pl->head;
		pl->head = b;
		pooled += size;
	} else {
		munmap(p, size);
	}
}

static uint64_t
used(void)
{
	return (sim_mem.shared + sim_mem.private_ + sim_other_bytes);
}

#include <execinfo.h>
__thread const char *sim_role = "?";
static struct { const char *role; void *bt[14]; int n; uint64_t cnt, ns, max; } bs[256];
static int nbs;
static pthread_mutex_t bs_lock = PTHREAD_MUTEX_INITIALIZER;
_Atomic uint64_t sim_want_bytes;	/* a program that takes pages as they come free */
/*
 * vm_page_alloc_list(): with no free pages the caller sleeps until there are
 * some.  It holds no map lock while it does.  Reserve 1/256 of RAM.
 */
static void
page_wait(size_t size)
{
	uint64_t t0, lim = sim.ram - sim.ram / 256;
	void *bt[14]; int n, i;
	if (used() + size <= lim) return;
	t0 = now_ns();
	while (used() + size > lim) IOSleep(1);
	t0 = now_ns() - t0;
	n = backtrace(bt, 14);
	pthread_mutex_lock(&bs_lock);
	for (i = 0; i < nbs; i++)
		if (bs[i].n == n && bs[i].role == sim_role && memcmp(bs[i].bt, bt, n * sizeof (void *)) == 0) break;
	if (i == nbs && nbs < 256) { nbs++; bs[i].n = n; bs[i].role = sim_role; memcpy(bs[i].bt, bt, sizeof (bt)); }
	if (i < 256) { bs[i].cnt++; bs[i].ns += t0; if (t0 > bs[i].max) bs[i].max = t0; }
	pthread_mutex_unlock(&bs_lock);
}
void
sim_block_report(void)
{
	for (int i = 0; i < nbs; i++) {
		printf("BLOCK %s n %llu ms %llu max %llu", bs[i].role, bs[i].cnt, bs[i].ns / 1000000, bs[i].max / 1000000);
		for (int j = 2; j < bs[i].n; j++) printf(" %p", bs[i].bt[j]);
		printf("\n");
	}
}
static void *
xnu_alloc(size_t size, uint64_t *map)
{
	int m = map == &sim_mem.private_;
	uint64_t t0, t1, ns = sim.cost[m].alloc;
	void *p = NULL;
	if (sim.full_vm)
		xnu_vm_page_wait(size);
	else if (sim.block)
		page_wait(size);
	t0 = now_ns();

	pthread_mutex_lock(&map_locks[m]);
	t1 = now_ns();
	pthread_mutex_lock(&host_lock);
	/* Each map holds 2/7 of RAM, as spl_start() describes. */
	if (*map + size <= sim.ram / 7 * 2 &&
	    (sim.full_vm || used() + size <= sim.ram))
		p = host_alloc(size);
	if (p != NULL) {
		__atomic_fetch_add(map, size, __ATOMIC_RELAXED);
		sim_mem.allocs++;
		sim_mem.alloc_bytes += size;
		sim_mem.peak = MAX(sim_mem.peak,
		    sim_mem.shared + sim_mem.private_);
		ns += sim.cost[m].alloc_page * howmany(size, PAGE_SIZE);
	} else {
		sim_mem.fails++;
	}
	sim_mem.map_wait_ns += t1 - t0;
	sim_mem.map_busy_ns += ns;
	pthread_mutex_unlock(&host_lock);
	spin_ns(ns);
	pthread_mutex_unlock(&map_locks[m]);
	return (p);
}

static void
xnu_free(void *p, size_t size, uint64_t *map)
{
	int m = map == &sim_mem.private_;
	uint64_t t0 = now_ns(), t1, ns = sim.cost[m].free +
	    sim.cost[m].free_page * howmany(size, PAGE_SIZE);

	pthread_mutex_lock(&map_locks[m]);
	t1 = now_ns();
	pthread_mutex_lock(&host_lock);
	host_free(p, size);
	__atomic_fetch_sub(map, size, __ATOMIC_RELAXED);
	sim_mem.frees++;
	sim_mem.free_bytes += size;
	sim_mem.map_wait_ns += t1 - t0;
	sim_mem.map_busy_ns += ns;
	pthread_mutex_unlock(&host_lock);
	spin_ns(ns);
	pthread_mutex_unlock(&map_locks[m]);
}

void *
IOMallocAligned(size_t size, size_t align)
{
	void *p = xnu_alloc(size, &sim_mem.shared);

	if (p != NULL && ((uintptr_t)p & (align - 1)) != 0)
		panic("IOMallocAligned: host gave %p for %zu bytes aligned to "
		    "%zu", p, size, align);
	return (p);
}
void IOFreeAligned(void *p, size_t s) { xnu_free(p, s, &sim_mem.shared); }
void *IOMallocData(size_t s) { return (xnu_alloc(s, &sim_mem.private_)); }
void IOFreeData(void *p, size_t s) { xnu_free(p, s, &sim_mem.private_); }

/* Pressure starts with under 1/16 of RAM free, and is urgent under 1/32. */
kern_return_t
mach_vm_pressure_monitor(boolean_t wait, unsigned int ns, unsigned int *rec,
    unsigned int *want)
{
	uint64_t u = used(), low = sim.ram - sim.ram / 16;

	(void) wait; (void) ns;
	if (sim.full_vm) {
		xnu_vm_monitor(rec, want);
		return (KERN_SUCCESS);
	}
	*rec = 0;
	*want = u > low && !sim.level_only ? (unsigned)((u - low) / PAGE_SIZE) : 0;
	return (KERN_SUCCESS);
}

kern_return_t
mach_vm_pressure_level_monitor(boolean_t wait, unsigned int *level)
{
	uint64_t u = used();

	(void) wait;
	if (sim.full_vm) {
		*level = xnu_vm_level();
		return (KERN_SUCCESS);
	}
	*level = u > sim.ram - sim.ram / 32 ? 2 :
	    u > sim.ram - sim.ram / 16 ? 1 : 0;
	return (KERN_SUCCESS);
}

int
getcpuid(void)
{
	size_t c = 0;
	pthread_cpu_number_np(&c);
	return ((int)(c % max_ncpus));
}

boolean_t
spl_use_iomallocdata(void)
{
#ifdef SPL_HAVE_IOMALLOCDATA
	return (B_TRUE);
#else
	return (B_FALSE);
#endif
}

/* The memory sizing and kmem startup from spl_start() in spl-osx.c. */
extern uint64_t spl_enforce_memory_caps;
extern _Atomic uint64_t spl_dynamic_memory_cap;

void
sim_start(void)
{
	int n = 0;
	size_t len = sizeof (n);

	sysctlbyname("hw.logicalcpu", &n, &len, NULL, 0);
	max_ncpus = boot_ncpus = n;
	spl_real_total_memory = sim.ram;
	spl_data_shared_memory = sim.ram / 7;
	if (spl_use_iomallocdata())
		spl_data_private_memory = sim.ram / 7;
	else if (sim.ram <= 16ULL << 30)
		spl_data_shared_memory = sim.ram / 5;
	/* The fork allowed half of RAM until October 2026; split it evenly. */
	if (sim.budget_pct != 0 && spl_use_iomallocdata()) {
		spl_data_private_memory = sim.ram / 200 * sim.budget_pct;
		spl_data_shared_memory = spl_data_private_memory / 80 * 100;
	} else if (sim.budget_pct != 0) {
		spl_data_shared_memory = sim.ram / 80 * sim.budget_pct;
	}
	spl_total_memory = spl_data_shared_memory * 80 / 100 +
	    spl_data_private_memory;
	physmem = spl_total_memory / PAGE_SIZE;
	if (sim.ram >= 64ULL << 30)
		spl_dynamic_memory_cap = spl_total_memory;
	else
		spl_enforce_memory_caps = 0;
	spl_kmem_init(spl_total_memory);
	spl_kmem_thread_init();
	spl_kmem_mp_init();
}

void
sim_stop(void)
{
	spl_kmem_thread_fini();
	spl_kmem_fini();
}

/* ---- looking inside arenas ---- */
extern vmem_t *spl_heap_arena, *heap_arena, *abd_arena, *abd_subpage_arena;
extern vmem_t *spl_default_arena;
extern vmem_t *spl_vmem_bucket_arena_by_size(size_t);

static vmem_t *
arena(int i, char *name, size_t len)
{
	vmem_t *fixed[] = { spl_heap_arena, heap_arena, abd_arena,
	    abd_subpage_arena, spl_default_arena };
	vmem_t *v = i < 5 ? fixed[i] : i < 18 ?
	    spl_vmem_bucket_arena_by_size(1UL << (12 + i - 5)) : NULL;

	if (v != NULL)
		strlcpy(name, v->vm_name, len);
	return (v);
}

void
sim_watch_arena_locks(void)
{
	char name[64];
	vmem_t *v;

	for (int i = 0; (v = arena(i, name, sizeof (name))) != NULL; i++) {
		mutex_enter(&v->vm_lock);
		strlcpy(lock_stats[n_lock_stats].name, name, 32);
		v->vm_lock.m_stat = n_lock_stats++;
		v->vm_lock.m_acquired = 0;
		mutex_exit(&v->vm_lock);
	}
}

void
sim_reset_stats(void)
{
	char name[64];
	vmem_t *v;

	for (int i = 0; (v = arena(i, name, sizeof (name))) != NULL; i++) {
		lock_stat_t *ls = &lock_stats[v->vm_lock.m_stat];
		mutex_enter(&v->vm_lock);
		memset(&ls->hold, 0, sizeof (ls->hold));
		ls->contended = ls->wait_ns = 0;
		mutex_exit(&v->vm_lock);
	}
	pthread_mutex_lock(&host_lock);
	sim_mem.allocs = sim_mem.frees = sim_mem.fails = 0;
	sim_mem.alloc_bytes = sim_mem.free_bytes = 0;
	sim_mem.map_wait_ns = sim_mem.map_busy_ns = 0;
	pthread_mutex_unlock(&host_lock);
}

int
sim_arena_info(const char *want, arena_info_t *ai)
{
	char name[64];
	vmem_t *v;

	for (int i = 0; (v = arena(i, name, sizeof (name))) != NULL; i++) {
		if (strcmp(name, want) != 0)
			continue;
		memset(ai, 0, sizeof (*ai));
		mutex_enter(&v->vm_lock);
		ai->inuse = v->vm_kstat.vk_mem_inuse.value.ui64;
		ai->import = v->vm_kstat.vk_mem_import.value.ui64;
		ai->total = v->vm_kstat.vk_mem_total.value.ui64;
		ai->waits = v->vm_kstat.vk_wait.value.ui64;
		ai->fails = v->vm_kstat.vk_fail.value.ui64;
		ai->parent_alloc = v->vm_kstat.vk_parent_alloc.value.ui64;
		ai->parent_free = v->vm_kstat.vk_parent_free.value.ui64;
		uint64_t run = 0;
		for (vmem_seg_t *s = v->vm_freelist[0].vs_knext; s != NULL;
		    s = s->vs_knext) {
			if (s->vs_start == 0) {
				run = 0;
				continue;
			}
			ai->free_segs++;
			ai->longest_list = MAX(ai->longest_list, ++run);
		}
		mutex_exit(&v->vm_lock);
		return (1);
	}
	return (0);
}
