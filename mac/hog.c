/*
 * Programs that take memory, as the simulator's freeze load does, and a
 * heartbeat to see how long the Mac pauses.
 *
 *	cc -O2 -Wall -o hog mac/hog.c
 *	./hog take MIB ROUNDS HOLD_S	4 processes share MIB between them, fill it
 *					with data that won't compress, hold it,
 *					exit; again.  Prints a CSV of events.
 *	./hog beat			CSV: when, and how long 7 small programs
 *					took to run, twice a second, until killed
 *
 * It stops taking at MAX_SWAP of swap, and gives up everything after LIMIT_S,
 * or if its parent goes.
 */
#include <sys/mman.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <signal.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define	PROCS		4
#define	STEP		(4UL << 20)
#define	MAX_SWAP	(16ULL << 30)
#define	LIMIT_S		180

extern char **environ;

static double
now(void)
{
	struct timeval tv;
	gettimeofday(&tv, NULL);
	return (tv.tv_sec + tv.tv_usec / 1e6);
}

static uint64_t
swap_used(void)
{
	struct xsw_usage u;
	size_t n = sizeof (u);
	return (sysctlbyname("vm.swapusage", &u, &n, NULL, 0) == 0 ?
	    u.xsu_used : 0);
}

static void
child(size_t bytes, int fd, pid_t parent)
{
	static char src[STEP + 4096];
	size_t got = 0;

	alarm(LIMIT_S);
	arc4random_buf(src, sizeof (src));
	char *p = mmap(NULL, bytes, PROT_READ | PROT_WRITE,
	    MAP_ANON | MAP_PRIVATE, -1, 0);
	if (p == MAP_FAILED)
		_exit(1);
	for (; got + STEP <= bytes; got += STEP) {
		if (getppid() != parent || swap_used() > MAX_SWAP)
			break;
		memcpy(p + got, src + got / STEP % 4096, STEP);
	}
	(void) write(fd, &got, sizeof (got));
	for (;;) {
		if (getppid() != parent)
			_exit(0);
		usleep(100000);
	}
}

static int
take(size_t mib, int rounds, double hold)
{
	pid_t me = getpid();

	printf("time,round,event,mib,swap_mib\n");
	for (int r = 1; r <= rounds; r++) {
		pid_t pid[PROCS];
		size_t got, all = 0;
		int fd[2];

		if (pipe(fd) != 0)
			return (1);
		printf("%.3f,%d,take,0,%llu\n", now(), r, swap_used() >> 20);
		for (int i = 0; i < PROCS; i++) {
			pid[i] = fork();
			if (pid[i] == 0)
				child((mib << 20) / PROCS, fd[1], me);
		}
		close(fd[1]);
		for (int i = 0; i < PROCS; i++)
			if (read(fd[0], &got, sizeof (got)) == sizeof (got))
				all += got;
		printf("%.3f,%d,full,%zu,%llu\n", now(), r, all >> 20,
		    swap_used() >> 20);
		usleep((useconds_t)(hold * 1e6));
		printf("%.3f,%d,drop,%zu,%llu\n", now(), r, all >> 20,
		    swap_used() >> 20);
		for (int i = 0; i < PROCS; i++)
			if (pid[i] > 0)
				kill(pid[i], SIGKILL);
		for (int i = 0; i < PROCS; i++)
			if (pid[i] > 0)
				waitpid(pid[i], NULL, 0);
		close(fd[0]);
	}
	printf("%.3f,%d,end,0,%llu\n", now(), rounds, swap_used() >> 20);
	return (0);
}

static int
beat(void)
{
	char *av[] = { "/usr/bin/true", NULL };

	printf("time,seconds\n");
	for (;;) {
		usleep(500000);
		double t = now();
		for (int i = 0; i < 7; i++) {
			pid_t p;
			if (posix_spawn(&p, av[0], NULL, NULL, av, environ) == 0)
				waitpid(p, NULL, 0);
		}
		printf("%.3f,%.3f\n", t, now() - t);
	}
}

int
main(int argc, char **argv)
{
	setvbuf(stdout, NULL, _IOLBF, 0);
	if (argc == 2 && !strcmp(argv[1], "beat"))
		return (beat());
	if (argc == 5 && !strcmp(argv[1], "take")) {
		alarm(LIMIT_S);
		return (take(strtoul(argv[2], NULL, 0), atoi(argv[3]),
		    atof(argv[4])));
	}
	fprintf(stderr, "usage: hog take MIB ROUNDS HOLD_S | hog beat\n");
	return (2);
}
