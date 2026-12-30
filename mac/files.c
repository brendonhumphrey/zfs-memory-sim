/*
 * Many small files, for mac/pressure.sh FILES=N.
 *	files make DIR N	create them, a thousand to a directory
 *	files warm DIR N	read the busy fifth, then the rest, until 3 GB
 *	files run DIR N	use them until SIGTERM
 * Sizes are 512 bytes to 64K, even across the powers of two.  Four operations
 * in five go to the busy fifth.  Of 1,000: 700 read a whole file, 149 stat() one,
 * 100 rewrite one from empty, 50 delete one and make it again, 1 lists a
 * directory with a stat() of each.  A thread writes only its own files, one in
 * THREADS, so a read can find one missing: that isn't an error.
 * run prints a line every 250 ms: time (s), then the total of each operation,
 * the total of the seconds they took, and the longest one that ended since, ms.
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#define	THREADS	4
#define	PER	1000
enum { READ, STAT, REWRITE, REMAKE, LIST, OPS };
static const char *dir, *mode;
static long n;
static atomic_long count[OPS], next, bytes;
static atomic_ullong spent, longest;
static volatile sig_atomic_t stop;
static char noise[1 << 20];
static void onterm(int s) { (void) s; stop = 1; }
static unsigned long long ns(void) { return (clock_gettime_nsec_np(CLOCK_UPTIME_RAW)); }
static void die(const char *w, const char *p) { fprintf(stderr, "%s %s: %s\n", w, p, strerror(errno)); exit(1); }
static void path(char *p, size_t z, long f) { snprintf(p, z, "%s/d%04ld/f%06ld", dir, f / PER, f); }
/* The same size each time for a file: 512 << 0 to 7. */
static size_t size(long f) { return ((size_t)512 << ((unsigned long)f * 2654435761ul >> 7) % 8); }
static void put(long f, int flags, unsigned *seed)
{
	char p[1024]; path(p, sizeof (p), f);
	int fd = open(p, O_WRONLY | O_CREAT | flags, 0644);
	if (fd < 0) die("open to write", p);
	size_t z = size(f);
	if (write(fd, noise + rand_r(seed) % (sizeof (noise) - z), z) != (ssize_t)z) die("write", p);
	if (close(fd) != 0) die("close", p);
}
static void get(long f)
{
	char p[1024], b[65536]; path(p, sizeof (p), f);
	int fd = open(p, O_RDONLY); ssize_t r;
	if (fd < 0) { if (errno == ENOENT) return; die("open to read", p); }
	while ((r = read(fd, b, sizeof (b))) > 0) atomic_fetch_add(&bytes, r);
	if (r < 0) die("read", p);
	close(fd);
}
static void list(long d)
{
	char p[1024]; struct dirent *e; struct stat s;
	snprintf(p, sizeof (p), "%s/d%04ld", dir, d);
	DIR *h = opendir(p); if (h == NULL) die("opendir", p);
	while ((e = readdir(h)) != NULL) (void) fstatat(dirfd(h), e->d_name, &s, AT_SYMLINK_NOFOLLOW);
	closedir(h);
}
/* Every fifth file is a busy one, so they share directories with the rest. */
static long pick(unsigned *seed)
{
	long f = ((long)rand_r(seed) * 32768 + rand_r(seed) % 32768) % n;
	return (rand_r(seed) % 5 ? f / 5 * 5 : f);
}
static void *work(void *arg)
{
	long me = (long)arg, f; unsigned seed = 1000 + (unsigned)me + (unsigned)getpid();
	if (*mode == 'm') { while ((f = atomic_fetch_add(&next, 1)) < n) put(f, O_EXCL, &seed); return (NULL); }
	if (*mode == 'w') {
		while (atomic_load(&bytes) < 3000000000l && (f = atomic_fetch_add(&next, 1)) < n)
			get(f < n / 5 ? f * 5 : f);
		return (NULL);
	}
	while (!stop) {
		int r = rand_r(&seed) % 1000, op = r < 700 ? READ : r < 849 ? STAT : r < 949 ? REWRITE : r < 999 ? REMAKE : LIST;
		char p[1024]; struct stat s; f = pick(&seed);
		if (op == REWRITE || op == REMAKE) f = f / (THREADS * 5) * (THREADS * 5) + f % 5 + me * 5;	/* mine, and as busy */
		if (f >= n) continue;
		unsigned long long t = ns();
		path(p, sizeof (p), f);
		switch (op) {
		case READ: get(f); break;
		case STAT: (void) stat(p, &s); break;
		case REWRITE: put(f, O_TRUNC, &seed); break;
		case REMAKE: if (unlink(p) != 0) die("unlink", p); put(f, O_EXCL, &seed); break;
		case LIST: list(f / PER); break;
		}
		t = ns() - t; atomic_fetch_add(&spent, t); atomic_fetch_add(&count[op], 1);
		unsigned long long m = atomic_load(&longest);
		while (t > m && !atomic_compare_exchange_weak(&longest, &m, t)) ;
	}
	return (NULL);
}
int main(int c, char **v)
{
	pthread_t t[THREADS];
	if (c != 4 || !strchr("mwr", *v[1]) || (n = atol(v[3])) < PER || n % PER) { fprintf(stderr, "files make|warm|run DIR N (thousands)\n"); return (1); }
	mode = v[1]; dir = v[2];
	arc4random_buf(noise, sizeof (noise)); signal(SIGTERM, onterm);
	if (*mode == 'm') for (long d = 0; d < n / PER; d++) {
		char p[1024]; snprintf(p, sizeof (p), "%s/d%04ld", dir, d); if (mkdir(p, 0755) != 0) die("mkdir", p);
	}
	for (long i = 0; i < THREADS; i++) pthread_create(&t[i], NULL, work, (void *)i);
	if (*mode == 'r') {
		printf("time,read,stat,rewrite,remake,list,busy_s,longest_ms\n");
		while (!stop) {
			struct timeval w; usleep(250000); gettimeofday(&w, NULL);
			printf("%ld.%03d", (long)w.tv_sec, (int)w.tv_usec / 1000);
			for (int i = 0; i < OPS; i++) printf(",%ld", atomic_load(&count[i]));
			printf(",%.3f,%.1f\n", atomic_load(&spent) / 1e9, atomic_exchange(&longest, 0) / 1e6); fflush(stdout);
		}
	}
	for (int i = 0; i < THREADS; i++) pthread_join(t[i], NULL);
	return (0);
}
