/*
 * Records a real Mac's memory signals, and the SPL's and ARC's kstats if the
 * kext is loaded, as CSV.  Needs no privileges and changes nothing.
 *
 *	cc -O2 -Wall -o record tools/record.c
 *	./record [-i ms] [-t seconds] > out.csv
 *
 * Free pages, the target and the level are what the simulator's XNU model
 * (sim/xnu_vm.c) makes up; "short" is the target less the free pages, which is
 * how XNU works out the pages it wants.  "waiting" is XNU's own count of pages
 * that threads are asleep for.  A name this system lacks is left empty.
 */
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <sys/sysctl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define	SPL	"kstat.spl.misc.spl_misc."
#define	ARC	"kstat.zfs.misc.arcstats."
static struct { const char *col, *name; int mib[CTL_MAXNAME]; size_t n; } v[] = {
	{ "target", "vm.vm_page_free_target" },
	{ "waiting", "vm.page_free_wanted" },
	{ "level", "kern.memorystatus_vm_pressure_level" },
	{ "spl_held", SPL "os_mem_alloc" },
	{ "spl_malloc_bytes", SPL "spl_osif_malloc_bytes" },
	{ "spl_free_bytes", SPL "spl_osif_free_bytes" },
	{ "spl_free", SPL "spl_spl_free" },
	{ "spl_wanted", SPL "spl_vm_pages_wanted" },
	{ "spl_level", SPL "spl_vm_pressure_level" },
	{ "arc_size", ARC "size" }, { "arc_c", ARC "c" },
	{ "arc_hits", ARC "hits" }, { "arc_misses", ARC "misses" },
	{ "mru_ghost_hits", ARC "mru_ghost_hits" },
	{ "mfu_ghost_hits", ARC "mfu_ghost_hits" },
	{ "spl_shared", SPL "os_mem_shared_alloc" },
	{ "spl_private", SPL "os_mem_private_alloc" },
	{ "timeouts", SPL "abd_data_throttle_timeouts" },
};
#define	NV	(int)(sizeof (v) / sizeof (v[0]))

int
main(int argc, char **argv)
{
	double ms = 10, secs = 0;
	int c;

	while ((c = getopt(argc, argv, "i:t:")) != -1) {
		if (c == 'i')
			ms = atof(optarg);
		else if (c == 't')
			secs = atof(optarg);
		else
			return (2);
	}
	if (ms < 1) {
		fprintf(stderr, "record: -i must be at least 1\n");
		return (2);
	}

	printf("t_ms,late_ms,slept_ms,free,short,active,inactive,speculative,wired,"
	    "file,anon,comp_pool,comp_held,pageins,pageouts,swapins,swapouts,"
	    "compressions,decompressions");
	for (int i = 0; i < NV; i++) {
		v[i].n = CTL_MAXNAME;
		if (sysctlnametomib(v[i].name, v[i].mib, &v[i].n) != 0)
			v[i].n = 0;
		printf(",%s", v[i].col);
	}
	printf("\n");

	mach_timebase_info_data_t tb;
	mach_timebase_info(&tb);
	double tick = (double)tb.numer / tb.denom / 1e6;	/* to ms */
	uint64_t t0 = mach_absolute_time();
	/* This clock runs on while the Mac sleeps; the other stops. */
	uint64_t c0 = mach_continuous_time() - t0;
	uint64_t step = (uint64_t)(ms / tick), due = t0;
	mach_port_t host = mach_host_self();

	for (;; due += step) {
		mach_wait_until(due);
		uint64_t now = mach_absolute_time();
		double t = (now - t0) * tick, late = (now - due) * tick;
		double slept = (double)(int64_t)(mach_continuous_time() -
		    mach_absolute_time() - c0) * tick;
		if (secs > 0 && t > secs * 1000)
			break;
		vm_statistics64_data_t s;
		mach_msg_type_number_t n = HOST_VM_INFO64_COUNT;
		if (host_statistics64(host, HOST_VM_INFO64,
		    (host_info64_t)&s, &n) != KERN_SUCCESS)
			continue;
		int64_t val[NV];
		int have[NV];
		for (int i = 0; i < NV; i++) {
			union { int32_t i32; int64_t i64; } u = { .i64 = 0 };
			size_t len = sizeof (u);
			have[i] = v[i].n && sysctl(v[i].mib, (u_int)v[i].n, &u,
			    &len, NULL, 0) == 0;
			val[i] = len == 4 ? u.i32 : u.i64;
		}
		/* host_statistics64 counts speculative pages as free. */
		int64_t fr = (int64_t)s.free_count - s.speculative_count;
		printf("%.2f,%.2f,%.0f,%lld,", t, late, slept > 1 ? slept : 0,
		    (long long)fr);
		if (have[0])
			printf("%lld", (long long)(val[0] > fr ? val[0] - fr : 0));
		printf(",%u,%u,%u,%u,%u,%u,%u,%llu,%llu,%llu,%llu,%llu,%llu,%llu",
		    s.active_count, s.inactive_count, s.speculative_count,
		    s.wire_count, s.external_page_count, s.internal_page_count,
		    s.compressor_page_count,
		    s.total_uncompressed_pages_in_compressor, s.pageins,
		    s.pageouts, s.swapins, s.swapouts, s.compressions,
		    s.decompressions);
		for (int i = 0; i < NV; i++)
			have[i] ? printf(",%lld", (long long)val[i]) :
			    printf(",");
		printf("\n");
		/* After a long stall, carry on from now, not in a burst. */
		if (late > ms)
			due = now;
	}
	return (0);
}
