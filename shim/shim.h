/*
 * Userspace stand-ins for the parts of XNU and the SPL that spl-kmem.c,
 * spl-vmem.c and spl-seg_kmem.c use.  Force-included ahead of every file, so
 * the allocator sources are compiled exactly as they are in the fork.
 */
#ifndef SPL_HARNESS_SHIM_H
#define	SPL_HARNESS_SHIM_H

#include <sys/types.h>
#include <sys/param.h>
#include <sys/time.h>
#include <sys/kernel.h>
#include <sys/sysctl.h>
#include <mach/mach.h>
#include <mach/vm_types.h>
#include <os/lock.h>
#include <pthread.h>
#include <sched.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <limits.h>
#include <errno.h>

#define	_KERNEL 1

/* Apple silicon's 16K pages, or an Intel Mac's 4K (make INTEL=1). */
#undef PAGE_SIZE
#undef PAGE_SHIFT
#undef PAGE_MASK
#ifdef SIM_INTEL
#define	PAGE_SHIFT	12
#else
#define	PAGE_SHIFT	14
#endif
#define	PAGE_SIZE	(1UL << PAGE_SHIFT)
#define	PAGE_MASK	(PAGE_SIZE - 1)
#define	btop(x)		((x) >> PAGE_SHIFT)

typedef unsigned long	ulong_t;
typedef unsigned int	uint_t;
typedef unsigned char	uchar_t;
typedef unsigned long long u_longlong_t;
typedef long long	longlong_t;
typedef int64_t		hrtime_t;
typedef uintptr_t	pc_t;
typedef short		pri_t;
typedef off_t		loff_t;
typedef uint64_t	pgcnt_t;
typedef struct timespec	timestruc_t;
int getcpuid(void);
#ifndef P2END
#define	P2END(x, align)	(-(~(x) & -(align)))
#endif
#define	B_FALSE	0
#define	B_TRUE	1

#define	NANOSEC		1000000000LL
#define	MICROSEC	1000000LL
#define	MILLISEC	1000LL
#define	SEC		1
#define	MSEC2NSEC(m)	((hrtime_t)(m) * (NANOSEC / MILLISEC))
#define	NSEC2MSEC(n)	((n) / (NANOSEC / MILLISEC))
#define	USEC2NSEC(m)	((hrtime_t)(m) * (NANOSEC / MICROSEC))
#define	NSEC2SEC(n)	((n) / NANOSEC)
#define	SEC2NSEC(m)	((hrtime_t)(m) * NANOSEC)
#define	hz		100
#define	SEC_TO_TICK(s)	((s) * hz)

#ifndef __DECONST
#define	__DECONST(t, v)	((t)(uintptr_t)(const void *)(v))
#endif
#define	SPA_MINBLOCKSHIFT	9
#define	SPA_MAXBLOCKSIZE	(16ULL << 20)

/* ---- clocks and sleeping ---- */
hrtime_t gethrtime(void);
int64_t zfs_lbolt(void);
static inline void
hrt2ts(hrtime_t t, struct timespec *ts)
{
	ts->tv_sec = t / NANOSEC;
	ts->tv_nsec = t % NANOSEC;
}
#define	ddi_get_lbolt()	zfs_lbolt()
void osx_delay(clock_t);
#define	delay osx_delay
void IOSleep(unsigned ms);
void IOSleepWithLeeway(unsigned ms, unsigned leeway);
void IODelay(unsigned us);

/* ---- atomics ---- */
#define	V64(p)	((volatile uint64_t *)(void *)(uintptr_t)(p))
#define	V32(p)	((volatile uint32_t *)(void *)(uintptr_t)(p))
#define	atomic_add_64(p, n)	\
	((void) __atomic_fetch_add(V64(p), (uint64_t)(n), __ATOMIC_SEQ_CST))
#define	atomic_sub_64(p, n)	\
	((void) __atomic_fetch_sub(V64(p), (uint64_t)(n), __ATOMIC_SEQ_CST))
#define	atomic_inc_64(p)	atomic_add_64(p, 1)
#define	atomic_dec_64(p)	atomic_sub_64(p, 1)
#define	atomic_inc_32_nv(p)	\
	__atomic_add_fetch(V32(p), 1, __ATOMIC_SEQ_CST)
#define	atomic_swap_64(p, n)	\
	__atomic_exchange_n(V64(p), (uint64_t)(n), __ATOMIC_SEQ_CST)
static inline uint32_t
atomic_cas_32(volatile uint32_t *p, uint32_t cmp, uint32_t new)
{
	(void) __atomic_compare_exchange_n(p, &cmp, new, 0,
	    __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
	return (cmp);
}
#define	spl_data_barrier()	__atomic_thread_fence(__ATOMIC_SEQ_CST)
#define	membar_producer()	spl_data_barrier()
#define	membar_consumer()	spl_data_barrier()

static inline int highbit(unsigned long long i) { return (flsll(i)); }
static inline int lowbit(unsigned long long i) { return (ffsll(i)); }

/* ---- mutexes: 40 bytes, as in the kernel, because kmem pads to it ---- */
typedef enum { MUTEX_DEFAULT = 6 } kmutex_type_t;
typedef struct kmutex {
	void		*m_owner;
	os_unfair_lock	m_lock;
	uint32_t	m_stat;		/* index into lock_stats, 0 = none */
	uint64_t	m_waiters;
	uint64_t	m_sleepers;
	hrtime_t	m_acquired;	/* only kept when m_stat != 0 */
} kmutex_t;
void spl_mutex_init(kmutex_t *, const char *, kmutex_type_t, void *);
void spl_mutex_destroy(kmutex_t *);
void spl_mutex_enter(kmutex_t *);
void spl_mutex_exit(kmutex_t *);
int spl_mutex_tryenter(kmutex_t *);
int spl_mutex_owned(kmutex_t *);
void *spl_mutex_owner(kmutex_t *);
#define	mutex_init(m, n, t, a)	spl_mutex_init(m, n, t, a)
#define	mutex_destroy	spl_mutex_destroy
#define	mutex_enter	spl_mutex_enter
#define	mutex_exit	spl_mutex_exit
#define	mutex_tryenter	spl_mutex_tryenter
#define	mutex_owned	spl_mutex_owned
#define	mutex_owner	spl_mutex_owner
#define	MUTEX_HELD(x)		mutex_owned(x)
#define	MUTEX_NOT_HELD(x)	(!mutex_owned(x))

/* ---- condition variables ---- */
typedef enum { CV_DEFAULT } kcv_type_t;
typedef struct cv {
	uint32_t	cv_seq;
	uint32_t	cv_waiters;
} kcondvar_t;
void cv_init(kcondvar_t *, const char *, kcv_type_t, void *);
void cv_destroy(kcondvar_t *);
void cv_signal(kcondvar_t *);
void cv_broadcast(kcondvar_t *);
int cv_wait(kcondvar_t *, kmutex_t *);
int cv_timedwait(kcondvar_t *, kmutex_t *, clock_t);
int cv_timedwait_hires(kcondvar_t *, kmutex_t *, hrtime_t, hrtime_t, int);

/* ---- threads, taskqs, timeouts, thread calls ---- */
typedef struct kthread kthread_t;
#define	current_thread()	((void *)pthread_self())
#define	curthread		((kthread_t *)current_thread())
#define	spl_current_thread()	curthread
kthread_t *spl_thread_create(void (*)(void *), void *);
#define	thread_create(stk, sz, fn, arg, len, pp, st, pri)	\
	spl_thread_create((fn), (void *)(uintptr_t)(arg))
#define	thread_exit()	pthread_exit(NULL)

typedef struct taskq taskq_t;
typedef uintptr_t taskqid_t;
typedef void (task_func_t)(void *);
#define	TASKQ_PREPOPULATE	0x0001
#define	TASKQID_INVALID	((taskqid_t)0)
#define	KPREEMPT_SYNC	0
#define	kpreempt(x)	sched_yield()
#define	TQ_SLEEP	0x00
#define	TQ_NOSLEEP	0x01
#define	TQ_NOALLOC	0x04
taskq_t *taskq_create(const char *, int, pri_t, int, int, uint_t);
taskqid_t taskq_dispatch(taskq_t *, task_func_t, void *, uint_t);
void taskq_wait(taskq_t *);
void taskq_destroy(taskq_t *);
int taskq_member(taskq_t *, kthread_t *);

void bsd_timeout(void (*)(void *), void *, struct timespec *);
void bsd_untimeout(void (*)(void *), void *);

typedef struct thread_call *thread_call_t;
typedef void *thread_call_param_t;
typedef void (*thread_call_func_t)(thread_call_param_t, thread_call_param_t);
#define	THREAD_CALL_PRIORITY_KERNEL	1
thread_call_t thread_call_allocate(thread_call_func_t, thread_call_param_t);
#define	thread_call_allocate_with_options(f, p, pri, o)	\
	thread_call_allocate((f), (p))
boolean_t thread_call_enter1(thread_call_t, thread_call_param_t);
boolean_t thread_call_cancel(thread_call_t);
boolean_t thread_call_free(thread_call_t);
vm_offset_t OSKernelStackRemaining(void);

typedef struct callb_cpr { kmutex_t *cc_lockp; } callb_cpr_t;
#define	CALLB_CPR_INIT(cp, l, f, n)	((cp)->cc_lockp = (l))
#define	CALLB_CPR_SAFE_BEGIN(cp)	((void)0)
#define	CALLB_CPR_SAFE_END(cp, l)	((void)0)
#define	CALLB_CPR_EXIT(cp)		mutex_exit((cp)->cc_lockp)

/* ---- the fake XNU's memory (sim/xnu_sim.c) ---- */
void *IOMallocAligned(size_t, size_t);
void IOFreeAligned(void *, size_t);
void *IOMallocData(size_t);
void IOFreeData(void *, size_t);
#define	IOMallocType(t)		((t *)calloc_libc(1, sizeof (t)))
#define	IOFreeType(p, t)	free(p)
void *calloc_libc(size_t, size_t);

/* ---- kstats: kept only so the allocator can fill them in ---- */
#define	KSTAT_STRLEN		255
#define	KSTAT_TYPE_NAMED	1
#define	KSTAT_DATA_INT32	1
#define	KSTAT_DATA_UINT32	2
#define	KSTAT_DATA_INT64	3
#define	KSTAT_DATA_UINT64	4
#define	KSTAT_FLAG_VIRTUAL	0x01
#define	KSTAT_FLAG_WRITABLE	0x04
#define	KSTAT_READ		0
#define	KSTAT_WRITE		1
typedef struct kstat_s {
	void		*ks_data;
	uint_t		ks_ndata;
	int		(*ks_update)(struct kstat_s *, int);
	void		*ks_private;
	kmutex_t	*ks_lock;
	char		ks_name[64];
} kstat_t;
typedef struct kstat_named_s {
	char	name[KSTAT_STRLEN];
	uchar_t	data_type;
	union {
		int32_t		i32;
		uint32_t	ui32;
		int64_t		i64;
		uint64_t	ui64;
	} value;
} kstat_named_t;
kstat_t *kstat_create(const char *, int, const char *, const char *, uchar_t,
    ulong_t, uchar_t);
#define	kstat_install(k)	((void)(k))
void kstat_delete(kstat_t *);
#define	spl_kstat_init()	((void)0)
#define	spl_kstat_fini()	((void)0)
#define	spl_tsd_init()		((void)0)
#define	spl_rwlock_init()	((void)0)
#define	spl_taskq_init()	((void)0)

/* ---- messages ---- */
#define	CE_CONT	0
#define	CE_NOTE	1
#define	CE_WARN	2
#define	CE_PANIC 3
void cmn_err(int, const char *, ...);
void panic(const char *, ...) __attribute__((noreturn));
void spl_bootlog(const char *, ...);
int spl_log(const char *, ...);

void read_random(void *, uint_t);
#define	EXPORT_SYMBOL(x)

uint64_t spl_tsd_size(void);
uint64_t spl_cpuid_source(void);

#include <sys/sysmacros.h>
#include <sys/debug.h>

/* Only for the allocator's own files, which define or call these. */
#ifdef SPL_HARNESS_ALLOCATOR
#define	calloc	spl_calloc
#define	printf	spl_log
#endif

#endif
