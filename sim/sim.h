/* Controls and counters for the simulated kernel. */
#ifndef SIM_H
#define	SIM_H
#include <stdint.h>
#include <stddef.h>

typedef struct sim_config {
	uint64_t ram;			/* bytes of simulated RAM */
	/*
	 * Cost of a call into XNU's VM, charged under that map's lock.
	 * [0]: the shared map, IOMallocAligned; [1]: the private one,
	 * IOMallocData.
	 */
	struct { uint64_t alloc, alloc_page, free, free_page; } cost[2];
	unsigned timer_speedup;		/* divides the 15 s maintenance timers */
	unsigned lowstack_ppm;		/* how often to pretend the stack is low */
	int level_only;			/* raise the level, never want pages */
	int block;			/* wait for free pages, as XNU does */
	int full_vm;			/* model all of memory: sim/xnu_vm.c */
	int budget_pct;			/* ZFS's share of RAM; 0: as the fork */
	int verbose;			/* print the allocator's own messages */
} sim_config_t;
extern sim_config_t sim;

typedef struct sim_mem {
	uint64_t shared, private_;	/* live bytes in each kernel map */
	uint64_t peak;
	uint64_t allocs, frees, fails;
	uint64_t alloc_bytes, free_bytes;
	uint64_t map_wait_ns;		/* queueing for the map lock */
	uint64_t map_busy_ns;		/* time inside it */
} sim_mem_t;
extern sim_mem_t sim_mem;
extern __thread const char *sim_role;
void sim_block_report(void);
extern _Atomic uint64_t sim_want_bytes;

/* Memory wanted by the rest of the machine; drives pressure and failure. */
extern _Atomic uint64_t sim_other_bytes;

#define	MAX_LOCK_STATS	32
#define	HIST_BUCKETS	512
typedef struct hist {
	uint64_t n, sum, max;
	uint64_t b[HIST_BUCKETS];	/* 8 linear steps per power of two */
} hist_t;
void hist_add(hist_t *, uint64_t);
void hist_merge(hist_t *, const hist_t *);
uint64_t hist_pct(const hist_t *, double);

typedef struct lock_stat {
	char name[32];
	hist_t hold;			/* updated with the lock held */
	uint64_t contended;		/* these two are atomic */
	uint64_t wait_ns;
} lock_stat_t;
extern lock_stat_t lock_stats[MAX_LOCK_STATS];
extern int n_lock_stats;

void sim_start(void);			/* what spl_start() does for kmem */
void sim_stop(void);
void sim_watch_arena_locks(void);
void sim_reset_stats(void);
uint64_t now_ns(void);
void spin_ns(uint64_t);

/*
 * Filled in by patches/trace.patch, zero without it: spl_free_thread()'s
 * passes, those that saw low memory, and those that then cancelled it, with
 * each reason that applied.
 */
extern uint64_t trace_passes, trace_low, trace_cancel, trace_just_alloced;
extern uint64_t trace_equilibrium, trace_reserve, trace_lots_free;

/* Reads an arena's counters without including the kernel headers. */
typedef struct arena_info {
	uint64_t inuse, import, total, waits, fails, parent_alloc, parent_free;
	uint64_t free_segs, longest_list;
} arena_info_t;
int sim_arena_info(const char *name, arena_info_t *);

/* ---- ZFS's own ARC reclaim code: sim/arc_real.c ---- */
extern _Atomic int64_t arc_size;
extern uint64_t arc_c, arc_c_min, arc_c_max;
extern boolean_t arc_no_grow, arc_warm;
extern _Atomic uint64_t arc_evictions, arc_evicted_bytes;
void arc_sim_start(uint64_t max);	/* 0: ZFS's default */
void arc_sim_stop(void);
void arc_sim_get(uint64_t size);
void arc_sim_set_max(uint64_t max);
uint64_t arc_sim_all_memory(void);
/* It calls these, in load/load.c. */
uint64_t load_evict_one(void);		/* bytes evicted, or 0 */
void load_reap_caches(void);

/* ---- the rest of the Mac's memory: sim/xnu_vm.c ---- */
typedef struct xnu_vm_config {
	double wired_mib;		/* macOS's own wired memory */
	double file_mib;		/* file cache, when there's room */
	double apps_mib;		/* programs in the background */
	double app_ratio, hog_ratio;	/* how well each one's data compresses */
	double compress_mibs, swap_mibs, file_mibs;	/* MiB/s */
	double sweep_s;			/* apps touch all they have this often */
	double hog_mib, hog_hold_s;	/* freeze: what the hogs take, and keep */
	unsigned hog_rounds;		/* how many times; 0: until the end */
} xnu_vm_config_t;
extern xnu_vm_config_t xnu_vm;
typedef struct xnu_vm_sample {
	double t, held, free, file, apps, hog, pool, swapped;
	unsigned level, wanted;
} xnu_vm_sample_t;
extern _Atomic uint64_t xnu_vm_waits, xnu_vm_wait_ns;
extern _Atomic unsigned xnu_vm_rounds;
void xnu_vm_start(int beat);
void xnu_vm_quit(void);
void xnu_vm_hog(int threads);
void xnu_vm_page_wait(size_t);
void xnu_vm_monitor(unsigned *reclaimed, unsigned *wanted);
unsigned xnu_vm_level(void);
double xnu_vm_time(void);
double xnu_vm_gaps(double from, double *over2);
void xnu_vm_sample(xnu_vm_sample_t *);
#endif
