/* Locks, condvars, threads, taskqs, timers and kstats for the harness. */
#include <os/os_sync_wait_on_address.h>
#include <errno.h>
#include <mach/mach_time.h>
#include <sys/vmem_impl.h>
#include "sim.h"

/* ---- clocks ---- */
uint64_t
now_ns(void)
{
	return (clock_gettime_nsec_np(CLOCK_UPTIME_RAW));
}

/* As in spl-time.c, this counts from the first call, not from boot. */
hrtime_t
gethrtime(void)
{
	static _Atomic uint64_t start;
	uint64_t s = start, zero = 0, now = now_ns();

	if (s == 0) {
		s = __c11_atomic_compare_exchange_strong(&start, &zero, now,
		    __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST) ? now : zero;
	}
	return (now > s ? now - s : 0);
}

int64_t zfs_lbolt(void) { return (now_ns() / 10000000); }

static void
sleep_ns(uint64_t ns)
{
	struct timespec ts = { ns / 1000000000, ns % 1000000000 };
	while (nanosleep(&ts, &ts) == -1 && errno == EINTR)
		;
}
void IOSleep(unsigned ms) { sleep_ns(ms * 1000000ULL); }
void IOSleepWithLeeway(unsigned ms, unsigned l) { (void) l; IOSleep(ms); }
void osx_delay(clock_t t) { sleep_ns(t * 10000000ULL); }

void
spin_ns(uint64_t ns)
{
	uint64_t end = now_ns() + ns;
	while (now_ns() < end)
		;
}
void IODelay(unsigned us) { spin_ns(us * 1000ULL); }

/* ---- histograms ---- */
void
hist_add(hist_t *h, uint64_t v)
{
	int i;

	if (v < 8) {
		i = (int)v;
	} else {
		int p = 63 - __builtin_clzll(v);
		i = (p - 2) * 8 + (int)((v >> (p - 3)) & 7);
	}
	h->b[i]++;
	h->n++;
	h->sum += v;
	if (v > h->max)
		h->max = v;
}

void
hist_merge(hist_t *d, const hist_t *s)
{
	for (int i = 0; i < HIST_BUCKETS; i++)
		d->b[i] += s->b[i];
	d->n += s->n;
	d->sum += s->sum;
	if (s->max > d->max)
		d->max = s->max;
}

/* Upper edge of the bucket holding the pct'th value (within 12.5%). */
uint64_t
hist_pct(const hist_t *h, double pct)
{
	uint64_t want = (uint64_t)(h->n * pct / 100.0), seen = 0;

	if (h->n == 0)
		return (0);
	for (int i = 0; i < HIST_BUCKETS; i++) {
		seen += h->b[i];
		if (seen > want) {
			uint64_t hi;
			if (i < 8)
				return (i);
			hi = ((uint64_t)(8 + (i & 7) + 1) << (i / 8 - 1)) - 1;
			return (hi < h->max ? hi : h->max);
		}
	}
	return (h->max);
}

/* ---- mutexes ---- */
lock_stat_t lock_stats[MAX_LOCK_STATS];
int n_lock_stats = 1;		/* 0 means "not watched" */

void
spl_mutex_init(kmutex_t *m, const char *n, kmutex_type_t t, void *a)
{
	(void) n; (void) t; (void) a;
	memset(m, 0, sizeof (*m));
	m->m_lock = OS_UNFAIR_LOCK_INIT;
}

void
spl_mutex_destroy(kmutex_t *m)
{
	if (m->m_owner != NULL)
		panic("mutex_destroy(%p): held", (void *)m);
}

int
spl_mutex_owned(kmutex_t *m)
{
	return (__atomic_load_n(&m->m_owner, __ATOMIC_RELAXED) ==
	    current_thread());
}

void *
spl_mutex_owner(kmutex_t *m)
{
	return (__atomic_load_n(&m->m_owner, __ATOMIC_RELAXED));
}

static inline void
set_owner(kmutex_t *m, void *o)
{
	__atomic_store_n(&m->m_owner, o, __ATOMIC_RELAXED);
}

int
spl_mutex_tryenter(kmutex_t *m)
{
	if (!os_unfair_lock_trylock(&m->m_lock))
		return (0);
	set_owner(m, current_thread());
	if (m->m_stat)
		m->m_acquired = now_ns();
	return (1);
}

void
spl_mutex_enter(kmutex_t *m)
{
	uint32_t st;

	if (spl_mutex_owned(m))
		panic("mutex_enter(%p): recursive", (void *)m);
	if (spl_mutex_tryenter(m))
		return;
	st = m->m_stat;
	if (st) {
		uint64_t t = now_ns();
		os_unfair_lock_lock(&m->m_lock);
		m->m_acquired = now_ns();
		atomic_inc_64(&lock_stats[st].contended);
		atomic_add_64(&lock_stats[st].wait_ns, m->m_acquired - t);
	} else {
		os_unfair_lock_lock(&m->m_lock);
	}
	set_owner(m, current_thread());
}

void
spl_mutex_exit(kmutex_t *m)
{
	if (!spl_mutex_owned(m))
		panic("mutex_exit(%p): not owner", (void *)m);
	if (m->m_stat && m->m_acquired)
		hist_add(&lock_stats[m->m_stat].hold, now_ns() - m->m_acquired);
	set_owner(m, NULL);
	os_unfair_lock_unlock(&m->m_lock);
}

/* ---- condvars, on the futex-like os_sync calls ---- */
void
cv_init(kcondvar_t *cv, const char *n, kcv_type_t t, void *a)
{
	(void) n; (void) t; (void) a;
	cv->cv_seq = cv->cv_waiters = 0;
}
void cv_destroy(kcondvar_t *cv) { (void) cv; }

static void
cv_wake(kcondvar_t *cv, int all)
{
	__atomic_fetch_add(&cv->cv_seq, 1, __ATOMIC_SEQ_CST);
	if (__atomic_load_n(&cv->cv_waiters, __ATOMIC_SEQ_CST) == 0)
		return;
	if (all)
		os_sync_wake_by_address_all(&cv->cv_seq, 4,
		    OS_SYNC_WAKE_BY_ADDRESS_NONE);
	else
		os_sync_wake_by_address_any(&cv->cv_seq, 4,
		    OS_SYNC_WAKE_BY_ADDRESS_NONE);
}
void cv_signal(kcondvar_t *cv) { cv_wake(cv, 0); }
void cv_broadcast(kcondvar_t *cv) { cv_wake(cv, 1); }

/* Returns 1 when woken and -1 on timeout, like the macOS SPL. */
static int
cv_block(kcondvar_t *cv, kmutex_t *m, int64_t ns)
{
	uint32_t seq;
	int r, e;

	__atomic_fetch_add(&cv->cv_waiters, 1, __ATOMIC_SEQ_CST);
	seq = __atomic_load_n(&cv->cv_seq, __ATOMIC_SEQ_CST);
	mutex_exit(m);
	if (ns < 0)
		r = os_sync_wait_on_address(&cv->cv_seq, seq, 4,
		    OS_SYNC_WAIT_ON_ADDRESS_NONE);
	else
		r = os_sync_wait_on_address_with_timeout(&cv->cv_seq, seq, 4,
		    OS_SYNC_WAIT_ON_ADDRESS_NONE, OS_CLOCK_MACH_ABSOLUTE_TIME,
		    ns ? ns : 1);
	e = errno;
	__atomic_fetch_sub(&cv->cv_waiters, 1, __ATOMIC_SEQ_CST);
	mutex_enter(m);
	return (r < 0 && e == ETIMEDOUT ? -1 : 1);
}
int cv_wait(kcondvar_t *cv, kmutex_t *m) { return (cv_block(cv, m, -1)); }

int
cv_timedwait(kcondvar_t *cv, kmutex_t *m, clock_t deadline)
{
	int64_t left = (int64_t)deadline - zfs_lbolt();
	return (left <= 0 ? -1 : cv_block(cv, m, left * 10000000));
}

int
cv_timedwait_hires(kcondvar_t *cv, kmutex_t *m, hrtime_t t, hrtime_t res,
    int flag)
{
	(void) res; (void) flag;
	return (cv_block(cv, m, t > 0 ? t : 1000));
}

/* ---- threads ---- */
struct tstart { void (*fn)(void *); void *arg; };
static void *
tmain(void *p)
{
	struct tstart s = *(struct tstart *)p;
	free(p);
	sim_role = "spl_thread";
	s.fn(s.arg);
	return (NULL);
}

kthread_t *
spl_thread_create(void (*fn)(void *), void *arg)
{
	pthread_t t;
	struct tstart *s = malloc(sizeof (*s));

	s->fn = fn;
	s->arg = arg;
	if (pthread_create(&t, NULL, tmain, s) != 0)
		panic("thread_create failed");
	pthread_detach(t);
	return ((kthread_t *)t);
}

/* ---- taskqs ---- */
struct ent { task_func_t *fn; void *arg; struct ent *next; };
struct taskq {
	pthread_mutex_t lock;
	pthread_cond_t work, idle;
	struct ent *head, **tail;
	int nthreads, busy, stop;
	pthread_t th[16];
	const char *name;
};

static void *
taskq_main(void *p)
{
	taskq_t *tq = p;
	sim_role = tq->name;

	pthread_mutex_lock(&tq->lock);
	for (;;) {
		struct ent *e;
		while ((e = tq->head) == NULL && !tq->stop)
			pthread_cond_wait(&tq->work, &tq->lock);
		if (e == NULL)
			break;
		if ((tq->head = e->next) == NULL)
			tq->tail = &tq->head;
		tq->busy++;
		pthread_mutex_unlock(&tq->lock);
		e->fn(e->arg);
		free(e);
		pthread_mutex_lock(&tq->lock);
		if (--tq->busy == 0 && tq->head == NULL)
			pthread_cond_broadcast(&tq->idle);
	}
	pthread_mutex_unlock(&tq->lock);
	return (NULL);
}

taskq_t *
taskq_create(const char *n, int nt, pri_t p, int min, int max, uint_t f)
{
	taskq_t *tq = calloc(1, sizeof (*tq));

	(void) n; (void) p; (void) min; (void) max; (void) f;
	pthread_mutex_init(&tq->lock, NULL);
	pthread_cond_init(&tq->work, NULL);
	pthread_cond_init(&tq->idle, NULL);
	tq->name = strdup(n);
	tq->tail = &tq->head;
	tq->nthreads = nt > 16 ? 16 : nt;
	for (int i = 0; i < tq->nthreads; i++)
		pthread_create(&tq->th[i], NULL, taskq_main, tq);
	return (tq);
}

taskqid_t
taskq_dispatch(taskq_t *tq, task_func_t fn, void *arg, uint_t f)
{
	struct ent *e = malloc(sizeof (*e));

	(void) f;
	e->fn = fn;
	e->arg = arg;
	e->next = NULL;
	pthread_mutex_lock(&tq->lock);
	*tq->tail = e;
	tq->tail = &e->next;
	pthread_cond_signal(&tq->work);
	pthread_mutex_unlock(&tq->lock);
	return (1);
}

void
taskq_wait(taskq_t *tq)
{
	pthread_mutex_lock(&tq->lock);
	while (tq->busy || tq->head)
		pthread_cond_wait(&tq->idle, &tq->lock);
	pthread_mutex_unlock(&tq->lock);
}

void
taskq_destroy(taskq_t *tq)
{
	taskq_wait(tq);
	pthread_mutex_lock(&tq->lock);
	tq->stop = 1;
	pthread_cond_broadcast(&tq->work);
	pthread_mutex_unlock(&tq->lock);
	for (int i = 0; i < tq->nthreads; i++)
		pthread_join(tq->th[i], NULL);
	free(tq);
}

int
taskq_member(taskq_t *tq, kthread_t *t)
{
	for (int i = 0; i < tq->nthreads; i++)
		if ((kthread_t *)tq->th[i] == t)
			return (1);
	return (0);
}

/* ---- timeouts, all run from one thread ---- */
struct tmo { void (*fn)(void *); void *arg; uint64_t when; struct tmo *next; };
static struct tmo *tmos;
static void *tmo_running;	/* fn being called */
static pthread_mutex_t tmo_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t tmo_cv = PTHREAD_COND_INITIALIZER;
static pthread_once_t tmo_once = PTHREAD_ONCE_INIT;

static void
tmo_main(void *unused)
{
	sim_role = "timer";
	(void) unused;
	pthread_mutex_lock(&tmo_lock);
	for (;;) {
		struct tmo **pp, **best = NULL, *t;
		for (pp = &tmos; *pp != NULL; pp = &(*pp)->next)
			if (best == NULL || (*pp)->when < (*best)->when)
				best = pp;
		if (best == NULL) {
			pthread_cond_wait(&tmo_cv, &tmo_lock);
			continue;
		}
		t = *best;
		uint64_t now = now_ns();
		if (t->when > now) {
			uint64_t d = t->when - now;
			struct timespec ts = { d / 1000000000, d % 1000000000 };
			pthread_cond_timedwait_relative_np(&tmo_cv, &tmo_lock,
			    &ts);
			continue;
		}
		*best = t->next;
		tmo_running = (void *)t->fn;
		pthread_mutex_unlock(&tmo_lock);
		t->fn(t->arg);
		free(t);
		pthread_mutex_lock(&tmo_lock);
		tmo_running = NULL;
		pthread_cond_broadcast(&tmo_cv);
	}
}
static void tmo_start(void) { spl_thread_create(tmo_main, NULL); }

void
bsd_timeout(void (*fn)(void *), void *arg, struct timespec *ts)
{
	struct tmo *t = malloc(sizeof (*t));

	pthread_once(&tmo_once, tmo_start);
	t->fn = fn;
	t->arg = arg;
	t->when = now_ns() + (ts->tv_sec * 1000000000ULL + ts->tv_nsec) /
	    (sim.timer_speedup ? sim.timer_speedup : 1);
	pthread_mutex_lock(&tmo_lock);
	t->next = tmos;
	tmos = t;
	pthread_cond_broadcast(&tmo_cv);
	pthread_mutex_unlock(&tmo_lock);
}

/* Unlike XNU's, this also waits for a running call, so teardown is safe. */
void
bsd_untimeout(void (*fn)(void *), void *arg)
{
	struct tmo **pp, *t;

	pthread_mutex_lock(&tmo_lock);
	while (tmo_running == (void *)fn)
		pthread_cond_wait(&tmo_cv, &tmo_lock);
	for (pp = &tmos; (t = *pp) != NULL; ) {
		if (t->fn == fn && t->arg == arg) {
			*pp = t->next;
			free(t);
		} else {
			pp = &t->next;
		}
	}
	pthread_mutex_unlock(&tmo_lock);
}

/* ---- thread calls: a detached thread per call, for vmem's split stack ---- */
struct thread_call { thread_call_func_t fn; void *p0; };
struct tcrun { thread_call_func_t fn; void *p0, *p1; };
static void
tc_main(void *p)
{
	struct tcrun r = *(struct tcrun *)p;
	free(p);
	r.fn(r.p0, r.p1);
}
thread_call_t
thread_call_allocate(thread_call_func_t fn, thread_call_param_t p0)
{
	thread_call_t t = malloc(sizeof (*t));
	t->fn = fn;
	t->p0 = p0;
	return (t);
}
boolean_t
thread_call_enter1(thread_call_t t, thread_call_param_t p1)
{
	struct tcrun *r = malloc(sizeof (*r));
	r->fn = t->fn;
	r->p0 = t->p0;
	r->p1 = p1;
	spl_thread_create(tc_main, r);
	return (FALSE);
}
boolean_t thread_call_cancel(thread_call_t t) { (void) t; return (FALSE); }
boolean_t thread_call_free(thread_call_t t) { free(t); return (TRUE); }

/*
 * Userspace stacks say nothing about kernel ones, so report plenty, except
 * for a chosen fraction of calls that exercise the worker-thread path.
 */
vm_offset_t
OSKernelStackRemaining(void)
{
	if (sim.lowstack_ppm != 0 &&
	    arc4random_uniform(1000000) < sim.lowstack_ppm)
		return (4096);
	return (12288);
}

/* ---- kstats and messages ---- */
kstat_t *
kstat_create(const char *m, int i, const char *n, const char *c, uchar_t t,
    ulong_t nd, uchar_t f)
{
	kstat_t *k = calloc(1, sizeof (*k));

	(void) m; (void) i; (void) c; (void) t; (void) nd; (void) f;
	(void) snprintf(k->ks_name, sizeof (k->ks_name), "%s", n);
	return (k);
}
void kstat_delete(kstat_t *k) { free(k); }
uint64_t spl_tsd_size(void) { return (0); }
uint64_t spl_cpuid_source(void) { return (0); }
void read_random(void *p, uint_t n) { arc4random_buf(p, n); }
void *calloc_libc(size_t n, size_t s) { return (calloc(n, s)); }

static void
vlog(const char *pre, const char *fmt, va_list ap)
{
	fputs(pre, stderr);
	vfprintf(stderr, fmt, ap);
}
#define	VLOG(pre, fmt) \
	do { va_list ap; va_start(ap, fmt); vlog(pre, fmt, ap); va_end(ap); \
	} while (0)

int
spl_log(const char *fmt, ...)
{
	if (sim.verbose)
		VLOG("", fmt);
	return (0);
}
void spl_bootlog(const char *fmt, ...) { if (sim.verbose) VLOG("", fmt); }

void
cmn_err(int level, const char *fmt, ...)
{
	if (sim.verbose || level >= CE_WARN) {
		VLOG("cmn_err: ", fmt);
		fputc('\n', stderr);
	}
	if (level == CE_PANIC)
		abort();
}
void
panic(const char *fmt, ...)
{
	VLOG("PANIC: ", fmt);
	fputc('\n', stderr);
	abort();
}
int
spl_panic(const char *file, const char *func, int line,
    const char *fmt, ...)
{
	fprintf(stderr, "%s:%d %s: ", file, line, func);
	VLOG("PANIC: ", fmt);
	abort();
}
int
assfail(const char *str, const char *file, int line)
{
	fprintf(stderr, "ASSERT(%s) at %s:%d\n", str, file, line);
	abort();
}
int getpcstack(uintptr_t *s, int n) { (void) s; (void) n; return (0); }
void print_symbol(uintptr_t s) { fprintf(stderr, "  %#lx\n", s); }

/* Counters kept by SPL files the harness doesn't build. */
int zfs_flags;
uint64_t zfs_threads, zfs_active_mutex, zfs_active_rwlock;
_Atomic unsigned int spl_lowest_vdev_disk_stack_remaining = UINT_MAX;
_Atomic unsigned int spl_lowest_zvol_stack_remaining = UINT_MAX;

/* Timeouts still pending; after teardown there should be none. */
int
sim_timeouts_left(void)
{
	int n = 0;

	pthread_mutex_lock(&tmo_lock);
	for (struct tmo *t = tmos; t != NULL; t = t->next)
		n++;
	pthread_mutex_unlock(&tmo_lock);
	return (n);
}
