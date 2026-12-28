/*
 * probe APPS_MB FILE > frames.csv
 *
 * Behaves like the app in front, to see how long the GUI would stall and why.
 * Sixty times a second, at the priority of the frontmost app, it does a small
 * frame's work and times each part:
 *   late   the timer woke it this long after it was due: no CPU
 *   spin   2 ms of arithmetic took this much longer than 2 ms: no CPU
 *   touch  reading 32 pages of its own 300 MB: were they compressed or swapped?
 *   alloc  mapping, writing and unmapping 1 MB: is there a free page?
 * A second thread reads 4K of a file on the startup disk ten times a second,
 * and a third does late and spin at an ordinary process's priority.  APPS_MB
 * is held by a child, like apps in the background, and read through every 30 s.
 *
 * Lines, times in ms:  F,start,total,late,spin,touch,alloc   a frame over 50 ms
 *   S,second,frames,worst frame,worst file read,worst late+spin of third thread
 */
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#ifdef __APPLE__
#include <pthread/qos.h>
#define	FRONT()	pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0)
#define	PLAIN()	pthread_set_qos_class_self_np(QOS_CLASS_DEFAULT, 0)
#else
#define	FRONT()	0
#define	PLAIN()	0
#endif

#define	FRAME	16666667ULL
#define	SET	(300ULL << 20)
#define	RING	4096

static uint64_t
ns(clockid_t c)
{
	struct timespec t;
	clock_gettime(c, &t);
	return (t.tv_sec * 1000000000ULL + t.tv_nsec);
}
#define	now()	ns(CLOCK_MONOTONIC)

static double
wall(void)
{
	struct timeval t;
	gettimeofday(&t, NULL);
	return (t.tv_sec + t.tv_usec / 1e6);
}

static void
until(uint64_t when)
{
	uint64_t n = now();
	if (when > n) {
		struct timespec t = { (when - n) / 1000000000,
		    (when - n) % 1000000000 };
		nanosleep(&t, NULL);
	}
}

/* Runs for 2 ms of CPU time; returns how much longer than that it took. */
static uint64_t
spin(void)
{
	uint64_t w = now(), c = ns(CLOCK_THREAD_CPUTIME_ID), e;
	static volatile uint64_t x;
	do {
		for (int i = 0; i < 2000; i++)
			x += i;
		e = ns(CLOCK_THREAD_CPUTIME_ID) - c;
	} while (e < 2000000);
	w = now() - w;
	return (w > e ? w - e : 0);
}

static void
fill(char *p, uint64_t len, int half)
{
	uint64_t s = 88172645463325252ULL + getpid(), *q = (uint64_t *)p;
	for (uint64_t i = 0; i < len / 8; i++) {
		s ^= s << 13; s ^= s >> 7; s ^= s << 17;
		/* Half of each page zeros: compresses about 2 to 1. */
		q[i] = half && (i & 1024) ? 0 : s;
	}
}

typedef struct { double at; float total, late, spin, touch, alloc; } frame_t;
static frame_t ring[RING];
static _Atomic uint64_t head;
static _Atomic uint64_t frames, worst, worst_file, worst_plain;

static void
raise_to(_Atomic uint64_t *p, uint64_t v)
{
	uint64_t o = atomic_load(p);
	while (v > o && !atomic_compare_exchange_weak(p, &o, v))
		;
}

static void *
front_main(void *arg)
{
	char *set = arg;
	size_t pg = getpagesize();
	uint64_t r = 1234567, due = now() + FRAME;
	volatile char sink = 0;

	(void) FRONT();
	for (;;) {
		until(due);
		double at = wall();
		uint64_t t0 = now(), late = t0 - due, sp, a, b, c;
		sp = spin();
		a = now();
		for (int i = 0; i < 32; i++) {
			r = r * 6364136223846793005ULL + 1442695040888963407ULL;
			sink += set[(r >> 20) % (SET / pg) * pg];
		}
		b = now();
		char *m = mmap(NULL, 1 << 20, PROT_READ | PROT_WRITE,
		    MAP_PRIVATE | MAP_ANON, -1, 0);
		if (m != MAP_FAILED) {
			for (size_t i = 0; i < 1 << 20; i += pg)
				m[i] = 1;
			munmap(m, 1 << 20);
		}
		c = now();
		uint64_t total = c - due;
		atomic_fetch_add(&frames, 1);
		raise_to(&worst, total);
		if (total > 50000000) {
			uint64_t h = atomic_load(&head);
			ring[h % RING] = (frame_t){ at - late / 1e9,
			    total / 1e6, late / 1e6, sp / 1e6, (b - a) / 1e6,
			    (c - b) / 1e6 };
			atomic_store(&head, h + 1);
		}
		due += FRAME;
		if (due < c)
			due = c + FRAME;	/* those frames were dropped */
	}
	return (NULL);
}

static void *
file_main(void *arg)
{
	int fd = open(arg, O_RDWR | O_CREAT, 0600);
	static char buf[1 << 20];
	uint64_t r = 99;

	(void) FRONT();
	if (fd < 0) {
		perror(arg);
		exit(1);
	}
	fill(buf, sizeof (buf), 0);
	for (int i = 0; i < 64; i++)
		if (pwrite(fd, buf, sizeof (buf), (off_t)i << 20) < 0)
			perror("probe file");
	fsync(fd);
#ifdef F_NOCACHE
	fcntl(fd, F_NOCACHE, 1);
#endif
	for (;;) {
		r = r * 6364136223846793005ULL + 1442695040888963407ULL;
		uint64_t t = now();
		if (pread(fd, buf, 4096, (off_t)((r >> 20) % 16384) << 12) < 0)
			perror("probe file");
		raise_to(&worst_file, now() - t);
		usleep(100000);
	}
	return (NULL);
}

static void *
plain_main(void *arg)
{
	(void) PLAIN();
	(void) arg;
	for (;;) {
		uint64_t due = now() + 50000000;
		until(due);
		uint64_t late = now() - due;
		raise_to(&worst_plain, late + spin());
	}
	return (NULL);
}

int
main(int argc, char **argv)
{
	if (argc != 3) {
		fprintf(stderr, "usage: probe APPS_MB FILE\n");
		return (1);
	}
	uint64_t apps = strtoull(argv[1], NULL, 10) << 20;
	pid_t child = 0;
	if (apps && (child = fork()) == 0) {
		pid_t parent = getppid();
		char *p = mmap(NULL, apps, PROT_READ | PROT_WRITE,
		    MAP_PRIVATE | MAP_ANON, -1, 0);
		if (p == MAP_FAILED)
			_exit(1);
		fill(p, apps, 1);
		volatile char sink = 0;
		size_t pg = getpagesize();
		for (uint64_t i = 0; getppid() == parent; i++) {
			sink += p[i * pg % apps];
			if (i % 256 == 0)
				usleep(30000000ULL * 256 / (apps / pg));
		}
		_exit(0);
	}
	char *set = mmap(NULL, SET, PROT_READ | PROT_WRITE,
	    MAP_PRIVATE | MAP_ANON, -1, 0);
	if (set == MAP_FAILED)
		return (1);
	fill(set, SET, 1);
	pthread_t t;
	pthread_create(&t, NULL, file_main, argv[2]);
	pthread_create(&t, NULL, plain_main, NULL);
	pthread_create(&t, NULL, front_main, set);
	setvbuf(stdout, NULL, _IOLBF, 0);
	for (uint64_t tail = 0;;) {
		sleep(1);
		uint64_t h = atomic_load(&head);
		if (h - tail > RING)
			tail = h - RING;
		for (; tail < h; tail++) {
			frame_t *f = &ring[tail % RING];
			printf("F,%.3f,%.1f,%.1f,%.1f,%.1f,%.1f\n", f->at,
			    f->total, f->late, f->spin, f->touch, f->alloc);
		}
		printf("S,%.3f,%llu,%.1f,%.1f,%.1f\n", wall(),
		    (unsigned long long)atomic_exchange(&frames, 0),
		    atomic_exchange(&worst, 0) / 1e6,
		    atomic_exchange(&worst_file, 0) / 1e6,
		    atomic_exchange(&worst_plain, 0) / 1e6);
		if (getppid() == 1)
			return (0);
	}
}
