/*
 * The rest of the Mac's memory, for the loads that need it (freeze, copy).
 *
 * All of RAM is in one of these: wired by macOS, held by ZFS, file cache,
 * apps, a program that grabs memory (the hog), the compressor's pool, or free.
 * The rules are XNU's, read in xnu-12377.121.6:
 *
 *  - Free memory is kept at a target, capped at 4,000 pages, and about 900 are
 *    reserved.  An ordinary thread that needs a page below the reserve sleeps
 *    until there's one: vm_page_wait().  What XNU "wants" is the target less
 *    what's free, so it tops out near 3,100 pages.
 *  - vm_pageout_scan() starts when free memory is 500 pages under the target
 *    and stops a little past it, so XNU wants a few hundred pages most of the
 *    time a Mac is busy.  ZFS hears of every one.  It takes file cache while there's more than a seventh of
 *    uncompressed memory, and otherwise compresses programs' memory.
 *  - The pressure level goes by how much of the memory that isn't wired is
 *    still uncompressed: warning under 1/2, critical under 12/35, and back to
 *    normal only above 6/10.  So it lingers.  Swapping starts under 4/10.
 *
 * The speeds are macOS 27's in an 8 GiB, 4-CPU VM on an M-series Mac, from
 * vm_stat in results/vm.  Not modelled: CPU time (everything here is free
 * except the waiting), jetsam, purgeable memory, and which pages are cold.
 */
#include <sys/kmem_impl.h>
#include <pthread.h>
#include <unistd.h>
#include "sim.h"

#define	MIB		(1024.0 * 1024.0)
#define	TARGET		(4000.0 * PAGE_SIZE)
#define	RESERVE		(900.0 * PAGE_SIZE)
#define	SCAN_FROM	(500.0 * PAGE_SIZE)
#define	SCAN_PAST	(100.0 * PAGE_SIZE)

xnu_vm_config_t xnu_vm = {
	.wired_mib = 720, .file_mib = 1000, .apps_mib = 2048,
	.app_ratio = 1.87, .hog_ratio = 1.03,
	.compress_mibs = 1200, .swap_mibs = 900, .file_mibs = 3000,
	.sweep_s = 30, .hog_mib = 10240, .hog_hold_s = 2,
};

typedef struct prog { double res, comp, swap, ratio; } prog_t;
static prog_t apps, hog;
static double file, file_full, pool;	/* pool: the compressor's own memory */
static double recent;			/* reclaimed in the last second or so */
static unsigned level;
static pthread_mutex_t vm = PTHREAD_MUTEX_INITIALIZER;
static pthread_t scan_th, sweep_th, hog_th[4], beat_th;
static _Atomic int vm_stop;
static _Atomic uint64_t ticket_next, ticket_now;	/* first come, served */
static double swapped_total;
_Atomic uint64_t xnu_vm_waits, xnu_vm_wait_ns;

static double
zfs_held(void)
{
	return ((double)sim_mem.shared + (double)sim_mem.private_);
}

static double
free_now(void)
{
	return ((double)sim.ram - xnu_vm.wired_mib * MIB - zfs_held() - file -
	    apps.res - hog.res - pool);
}

/* Bytes of a program's memory turned into compressed ones, or back. */
static double
squash(prog_t *p, double want)
{
	double n = MIN(want, p->res);
	p->res -= n;
	p->comp += n;
	pool += n / p->ratio;
	return (n - n / p->ratio);
}

/* vm_pageout_scan() and the compressor's threads, every millisecond. */
static void *
scan_main(void *unused)
{
	uint64_t last = now_ns();

	(void) unused;
	while (!vm_stop) {
		usleep(1000);
		uint64_t t = now_ns();
		double dt = MIN((t - last) / 1e9, 0.05);
		last = t;
		pthread_mutex_lock(&vm);
		/* It starts below vm_page_free_min and stops past the target. */
		static int scanning;
		double low = TARGET - free_now();
		if (low > SCAN_FROM)
			scanning = 1;
		else if (low < -SCAN_PAST)
			scanning = 0;
		double need = scanning ? low + SCAN_PAST + PAGE_SIZE : MIN(low, 0);
		recent -= recent * dt;
		if (need > 0) {
			double nc = apps.res + hog.res + file +
			    MAX(free_now(), 0);
			double f = MIN(MIN(need, xnu_vm.file_mibs * MIB * dt),
			    MAX(file - nc / 7, 0));
			file -= f;
			need -= f;
			recent += f;
			/* Both programs' memory in proportion. */
			double todo = MIN(xnu_vm.compress_mibs * MIB * dt,
			    apps.res + hog.res);
			double all = apps.res + hog.res;
			if (need > 0 && all > 0) {
				double a = todo * apps.res / all, got;
				/* No more than it takes to meet the target. */
				double full = (a - a / apps.ratio) +
				    ((todo - a) - (todo - a) / hog.ratio);
				double k = full > need ? need / full : 1;
				got = squash(&apps, a * k);
				got += squash(&hog, (todo - a) * k);
				recent += got;
			}
		} else if (!scanning && file < file_full) {
			file += MIN(-need, 30 * MIB * dt);
		}
		double fr = MAX(free_now(), 0);
		double nc = apps.res + hog.res + file + fr, av = nc + pool;
		/* compressor_needs_to_swap() */
		if ((nc < av * 0.4 || fr < RESERVE - 256 * PAGE_SIZE) &&
		    pool > 0) {
			double out = MIN(pool, xnu_vm.swap_mibs * MIB * dt);
			double ca = apps.comp / apps.ratio;
			double ch = hog.comp / hog.ratio;
			double sa = ca + ch > 0 ? out * ca / (ca + ch) : 0;
			double sh = MIN(out - sa, ch);
			apps.comp -= sa * apps.ratio;
			apps.swap += sa * apps.ratio;
			hog.comp -= sh * hog.ratio;
			hog.swap += sh * hog.ratio;
			pool -= sa + sh;
			swapped_total += sa + sh;
			recent += sa + sh;
		}
		/* vm_pressure_response() */
		if (level == 0 && nc < av / 2)
			level = 1;
		if (level == 1 && nc < av * 12 / 35)
			level = 2;
		if (level == 2 && nc > av * 14 / 35)
			level = 1;
		if (level >= 1 && nc > av * 0.6)
			level = 0;
		pthread_mutex_unlock(&vm);
	}
	return (NULL);
}

/*
 * Waits for its turn and for free pages above the reserve, then runs take()
 * with the lock held.  Returns the ns it waited.
 */
static uint64_t
with_pages(double size, void (*take)(double, void *), void *arg)
{
	uint64_t t0 = now_ns(), me = ticket_next++;
	int waited = 0;

	for (;;) {
		pthread_mutex_lock(&vm);
		if (vm_stop || (ticket_now == me &&
		    free_now() - size >= RESERVE)) {
			if (take != NULL)
				take(size, arg);
			if (ticket_now <= me)
				ticket_now = me + 1;
			pthread_mutex_unlock(&vm);
			break;
		}
		pthread_mutex_unlock(&vm);
		waited = 1;
		usleep(200);
	}
	t0 = now_ns() - t0;
	if (waited) {
		xnu_vm_waits++;
		xnu_vm_wait_ns += t0;
	}
	return (t0);
}

static void take_res(double n, void *p) { ((prog_t *)p)->res += n; }

/* Background apps touch all their memory every sweep_s seconds. */
static void *
sweep_main(void *unused)
{
	(void) unused;
	while (!vm_stop) {
		IOSleep(10);
		pthread_mutex_lock(&vm);
		double all = apps.res + apps.comp + apps.swap;
		double n = all / xnu_vm.sweep_s / 100;
		double c = all > 0 ? n * apps.comp / all : 0;
		double s = all > 0 ? n * apps.swap / all : 0;
		pthread_mutex_unlock(&vm);
		if (c + s < 1)
			continue;
		(void) with_pages(c + s, NULL, NULL);
		pthread_mutex_lock(&vm);
		c = MIN(c, apps.comp);
		s = MIN(s, apps.swap);
		apps.comp -= c;
		pool -= c / apps.ratio;
		apps.swap -= s;
		apps.res += c + s;
		pthread_mutex_unlock(&vm);
	}
	return (NULL);
}

/*
 * The hog of hang.sh freeze and mac/hog.c: four programs, 2.5 GB each of data
 * that won't compress, as fast as they can; keep it two seconds; all let go;
 * again, for ever or hog_rounds times.
 */
static pthread_mutex_t round_m = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t round_c = PTHREAD_COND_INITIALIZER;
static int round_in, hog_threads;
_Atomic unsigned xnu_vm_rounds;
static void *
hog_main(void *unused)
{
	(void) unused;
	while (!vm_stop && (xnu_vm.hog_rounds == 0 ||
	    xnu_vm_rounds < xnu_vm.hog_rounds)) {
		for (int i = 0; i < xnu_vm.hog_mib / hog_threads / 4 &&
		    !vm_stop; i++) {
			usleep(700);	/* copying 4 MB */
			(void) with_pages(4 * MIB, take_res, &hog);
		}
		for (int i = 0; i < xnu_vm.hog_hold_s * 10 && !vm_stop; i++)
			IOSleep(100);
		pthread_mutex_lock(&round_m);
		unsigned r = xnu_vm_rounds;
		if (++round_in == hog_threads) {
			round_in = 0;
			pthread_mutex_lock(&vm);
			pool -= hog.comp / hog.ratio;
			hog.res = hog.comp = hog.swap = 0;
			pthread_mutex_unlock(&vm);
			xnu_vm_rounds++;
			pthread_cond_broadcast(&round_c);
		} else {
			while (r == xnu_vm_rounds && !vm_stop)
				pthread_cond_wait(&round_c, &round_m);
		}
		pthread_mutex_unlock(&round_m);
	}
	return (NULL);
}

/*
 * hang.sh's heartbeat: half a second's sleep, then a few small programs one
 * after another, each of which needs some pages to start.
 */
#define	MAX_BEATS	4096
static struct { double at, gap; } beats[MAX_BEATS];
static _Atomic int n_beats;
static double t_start;
static void *
beat_main(void *unused)
{
	double prev = now_ns() / 1e9;

	(void) unused;
	while (!vm_stop) {
		IOSleep(500);
		for (int i = 0; i < 7 && !vm_stop; i++)
			for (int j = 0; j < 4; j++)
				(void) with_pages(32 * PAGE_SIZE, NULL, NULL);
		double t = now_ns() / 1e9;
		if (n_beats < MAX_BEATS) {
			beats[n_beats].at = prev - t_start;
			beats[n_beats].gap = t - prev;
			n_beats++;
		}
		prev = t;
	}
	return (NULL);
}

/* ---- for the simulator ---- */
void
xnu_vm_page_wait(size_t size)
{
	(void) with_pages(size, NULL, NULL);
}

void
xnu_vm_monitor(unsigned *reclaimed, unsigned *wanted)
{
	pthread_mutex_lock(&vm);
	double w = TARGET - free_now();
	*wanted = w > 0 ? (unsigned)(w / PAGE_SIZE) : 0;
	*reclaimed = (unsigned)(recent / PAGE_SIZE);
	pthread_mutex_unlock(&vm);
}
unsigned xnu_vm_level(void) { return (level); }

void
xnu_vm_start(int beat)
{
	double left;

	t_start = now_ns() / 1e9;
	apps = (prog_t){ .ratio = xnu_vm.app_ratio };
	hog = (prog_t){ .ratio = xnu_vm.hog_ratio };
	file = file_full = xnu_vm.file_mib * MIB;
	left = free_now() - TARGET;
	apps.res = MIN(xnu_vm.apps_mib * MIB, left);
	apps.comp = xnu_vm.apps_mib * MIB - apps.res;
	pool = apps.comp / apps.ratio;
	pthread_create(&scan_th, NULL, scan_main, NULL);
	pthread_create(&sweep_th, NULL, sweep_main, NULL);
	if (beat)
		pthread_create(&beat_th, NULL, beat_main, NULL);
}

void
xnu_vm_hog(int threads)
{
	hog_threads = threads;
	for (int i = 0; i < threads; i++)
		pthread_create(&hog_th[i], NULL, hog_main, NULL);
}

void
xnu_vm_quit(void)
{
	vm_stop = 1;
	pthread_mutex_lock(&round_m);
	pthread_cond_broadcast(&round_c);
	pthread_mutex_unlock(&round_m);
	for (int i = 0; i < hog_threads; i++)
		pthread_join(hog_th[i], NULL);
	pthread_join(scan_th, NULL);
	pthread_join(sweep_th, NULL);
	if (beat_th)
		pthread_join(beat_th, NULL);
}

/* Longest gap between beats since a time, and the total of those over 2 s. */
double
xnu_vm_gaps(double from, double *over2)
{
	double m = 0;

	*over2 = 0;
	for (int i = 0; i < n_beats; i++) {
		if (beats[i].at < from)
			continue;
		m = MAX(m, beats[i].gap);
		if (beats[i].gap > 2)
			*over2 += beats[i].gap;
	}
	return (m);
}
double xnu_vm_time(void) { return (now_ns() / 1e9 - t_start); }

void
xnu_vm_sample(xnu_vm_sample_t *s)
{
	unsigned r;

	pthread_mutex_lock(&vm);
	s->t = xnu_vm_time();
	s->held = zfs_held() / MIB;
	s->free = free_now() / MIB;
	s->file = file / MIB;
	s->apps = apps.res / MIB;
	s->hog = hog.res / MIB;
	s->pool = pool / MIB;
	s->swapped = swapped_total / MIB;
	s->level = level;
	pthread_mutex_unlock(&vm);
	xnu_vm_monitor(&r, &s->wanted);
}
