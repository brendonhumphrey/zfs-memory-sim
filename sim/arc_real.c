/*
 * ZFS's own ARC sizing and reclaim code, running in the simulator.
 *
 * arc_real.inc is copied from the fork when this is built (tools/
 * arc-extract.sh), so arc_reclaim_thread() and what decides the ARC's size
 * are the real ones, patches included.  Only what they stand on is replaced:
 * the lists of buffers (load/load.c has a simpler ARC), the evict thread's
 * choice of what to evict, and zthrs.
 */
#include <sys/kmem_impl.h>
#include <sys/list.h>
#include "sim.h"

/* ---- arc.c's variables, with its defaults ---- */
_Atomic int64_t arc_size;		/* arc_sums.arcstat_size */
uint64_t arc_c, arc_c_min, arc_c_max;
boolean_t arc_no_grow, arc_warm;
static uint64_t arc_sys_free, arc_need_free, arc_dnode_limit = ~0ULL >> 2;
static hrtime_t arc_growtime;
static uint_t arc_shrink_shift = 7, zfs_arc_no_grow_shift = 5;
static uint_t arc_grow_retry = 5;
static const int arc_kmem_cache_reap_retry_ms = 1000;
static int zfs_arc_overflow_shift = 8, zfs_max_recordsize = 16 << 20;
_Atomic uint64_t arc_evictions, arc_evicted_bytes;

#define	SPA_OLD_MAXBLOCKSIZE	(1ULL << 17)
typedef struct { _Atomic int64_t *p; } aggsum_t;
static _Atomic int64_t arc_dnode_size;
static struct { aggsum_t arcstat_size, arcstat_dnode_size; } arc_sums = {
	{ &arc_size }, { &arc_dnode_size } };
#define	aggsum_value(a)		((uint64_t)*(a)->p)
#define	aggsum_lower_bound(a)	(*(a)->p)
#define	aggsum_upper_bound(a)	((uint64_t)*(a)->p)
#define	aggsum_compare(a, b)	\
	((uint64_t)*(a)->p < (b) ? -1 : (uint64_t)*(a)->p > (b))
#define	atomic_add_64_nv(p, n)	__atomic_add_fetch((p), (n), __ATOMIC_SEQ_CST)

/* ---- a small zthr ---- */
typedef struct zthr zthr_t;
struct zthr {
	boolean_t (*check)(void *, zthr_t *);
	void (*func)(void *, zthr_t *);
	kmutex_t lock;
	kcondvar_t cv;
	int cancel, done;
	const char *name;
};
static zthr_t evict_z, reap_z;
static zthr_t *arc_evict_zthr = &evict_z, *arc_reap_zthr = &reap_z;
static int zthr_iscancelled(zthr_t *z) { return (z->cancel); }

static void
zthr_main(void *v)
{
	zthr_t *z = v;

	sim_role = z->name;
	mutex_enter(&z->lock);
	while (!z->cancel) {
		if (z->check(NULL, z)) {
			mutex_exit(&z->lock);
			z->func(NULL, z);
			mutex_enter(&z->lock);
		} else {
			(void) cv_timedwait_hires(&z->cv, &z->lock,
			    SEC2NSEC(1), 0, 0);
		}
	}
	z->done = 1;
	cv_broadcast(&z->cv);
	mutex_exit(&z->lock);
}

static void
zthr_start(zthr_t *z, const char *name, boolean_t (*check)(void *, zthr_t *),
    void (*func)(void *, zthr_t *))
{
	z->name = name;
	z->check = check;
	z->func = func;
	mutex_init(&z->lock, NULL, MUTEX_DEFAULT, NULL);
	cv_init(&z->cv, NULL, CV_DEFAULT, NULL);
	(void) thread_create(NULL, 0, zthr_main, z, 0, 0, 0, 0);
}

static void
zthr_wakeup(zthr_t *z)
{
	mutex_enter(&z->lock);
	cv_broadcast(&z->cv);
	mutex_exit(&z->lock);
}

static void
zthr_stop(zthr_t *z)
{
	mutex_enter(&z->lock);
	z->cancel = 1;
	cv_broadcast(&z->cv);
	while (!z->done)
		cv_wait(&z->cv, &z->lock);
	mutex_exit(&z->lock);
}

/* ---- threads waiting for eviction, as in arc.c ---- */
typedef struct arc_evict_waiter {
	list_node_t aew_node;
	kcondvar_t aew_cv;
	uint64_t aew_count;
} arc_evict_waiter_t;
static kmutex_t arc_evict_lock;
static list_t arc_evict_waiters;
static uint64_t arc_evict_count;
static boolean_t arc_evict_needed;

/* ---- what arc_os.c declares, and what this doesn't model ---- */
static kmutex_t arc_reclaim_lock;
static kcondvar_t arc_reclaim_thread_cv, arc_reclaim_waiters_cv;
static boolean_t arc_reclaim_thread_exit;
static _Atomic boolean_t arc_reclaim_in_loop;
typedef int fstrans_cookie_t;
#define	spl_fstrans_mark()		0
#define	spl_fstrans_unmark(c)		((void)(c))
#define	zfs_zstd_cache_reap_now()	((void)0)
#define	dbuf_cache_reduce_target_size()	((void)0)
#undef	DTRACE_PROBE3
#define	DTRACE_PROBE3(...)		((void)0)
#define	FTAG				__func__
extern size_t kmem_size(void);
extern int64_t spl_free_wrapper(void);
extern int64_t spl_free_manual_pressure_wrapper(void);
extern void spl_free_set_pressure(int64_t);
extern boolean_t spl_should_arc_no_grow(void);
#ifndef	callb_generic_cpr
#define	callb_generic_cpr		NULL
#endif
/* The load's caches stand for the zio, header and ABD caches. */
#define	arc_kmem_reap_soon()		load_reap_caches()

#define	printf	spl_log
#include "arc_real.inc"
#undef	printf

/* arc_evict(): down to the target, a batch at a time. */
static boolean_t
evict_check(void *arg, zthr_t *z)
{
	(void) arg; (void) z;
	return (arc_evict_needed);
}

static void
evict_func(void *arg, zthr_t *z)
{
	arc_evict_waiter_t *aw;
	uint64_t evicted = 0;

	(void) arg;
	while (!z->cancel && (uint64_t)arc_size > arc_c) {
		uint64_t before = arc_size, got = 0;

		for (int i = 0; i < 32 && (uint64_t)arc_size > arc_c; i++) {
			uint64_t n = load_evict_one();
			if (n == 0)
				break;
			got += n;
			arc_evictions++;
		}
		(void) before;
		evicted += got;
		arc_evicted_bytes += got;
		/* From arc_evict_state_impl(). */
		mutex_enter(&arc_evict_lock);
		arc_evict_count += got;
		if (arc_free_memory() > arc_sys_free / 2)
			while ((aw = list_head(&arc_evict_waiters)) != NULL &&
			    aw->aew_count <= arc_evict_count) {
				list_remove(&arc_evict_waiters, aw);
				cv_signal(&aw->aew_cv);
			}
		arc_set_need_free();
		mutex_exit(&arc_evict_lock);
		if (got == 0)
			break;
	}
	/* From arc_evict_cb(). */
	mutex_enter(&arc_evict_lock);
	arc_evict_needed = !zthr_iscancelled(z) &&
	    evicted > 0 && aggsum_compare(&arc_sums.arcstat_size, arc_c) > 0;
	if (!arc_evict_needed) {
		while ((aw = list_remove_head(&arc_evict_waiters)) != NULL)
			cv_signal(&aw->aew_cv);
		arc_set_need_free();
	}
	mutex_exit(&arc_evict_lock);
}

/* ---- for the loads ---- */
/* What arc_get_data_impl() does before it allocates. */
void
arc_sim_get(uint64_t size)
{
	arc_adapt(size);
	arc_wait_for_eviction(size * 2, B_TRUE, B_FALSE);
}

/* A new limit, as arc_tuning_update() sets it. */
void
arc_sim_set_max(uint64_t max)
{
	arc_c_max = MAX(max, arc_c_min);
	arc_c = MIN(arc_c, arc_c_max);
	mutex_enter(&arc_evict_lock);
	arc_evict_needed = B_TRUE;
	mutex_exit(&arc_evict_lock);
	zthr_wakeup(arc_evict_zthr);
}

uint64_t arc_sim_all_memory(void) { return (arc_all_memory()); }

/* arc_lowmem_init(), arc_set_limits(), arc_init() and arc_os_init(). */
void
arc_sim_start(uint64_t max)
{
	uint64_t all = arc_all_memory();

	arc_sys_free = all / 128;
	arc_c_min = MAX(all / 32, 32ULL << 20);
	arc_c_max = max != 0 ? max : MAX(all, arc_c_min);
	arc_c = arc_c_min;
	mutex_init(&arc_evict_lock, NULL, MUTEX_DEFAULT, NULL);
	list_create(&arc_evict_waiters, sizeof (arc_evict_waiter_t),
	    offsetof(arc_evict_waiter_t, aew_node));
	mutex_init(&arc_reclaim_lock, NULL, MUTEX_DEFAULT, NULL);
	cv_init(&arc_reclaim_thread_cv, NULL, CV_DEFAULT, NULL);
	cv_init(&arc_reclaim_waiters_cv, NULL, CV_DEFAULT, NULL);
	zthr_start(&evict_z, "arc_evict", evict_check, evict_func);
	zthr_start(&reap_z, "arc_reap", arc_reap_cb_check, arc_reap_cb);
	(void) thread_create(NULL, 0, arc_reclaim_thread, NULL, 0, 0, 0, 0);
}

void
arc_sim_stop(void)
{
	mutex_enter(&arc_reclaim_lock);
	arc_reclaim_thread_exit = B_TRUE;
	while (arc_reclaim_thread_exit) {
		cv_signal(&arc_reclaim_thread_cv);
		(void) cv_timedwait_hires(&arc_reclaim_thread_cv,
		    &arc_reclaim_lock, MSEC2NSEC(50), 0, 0);
	}
	mutex_exit(&arc_reclaim_lock);
	zthr_stop(&evict_z);
	zthr_stop(&reap_z);
}
