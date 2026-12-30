#!/usr/sbin/dtrace -s
/*
 * Who makes the ARC smaller: counts the calls that lower its target, and the
 * requests for memory that lead to them, by stack.  Prints on exit.
 */
#pragma D option quiet
#pragma D option stackframes=8

fbt:org.openzfsonosx.zfs:arc_reduce_target_size:entry,
fbt:org.openzfsonosx.zfs:spl_free_set_and_wait_pressure:entry,
fbt:org.openzfsonosx.zfs:spl_free_set_pressure_additive:entry,
fbt:org.openzfsonosx.zfs:spl_free_set_emergency_pressure_additive:entry,
fbt:org.openzfsonosx.zfs:spl_free_set_fast_pressure:entry,
fbt:org.openzfsonosx.zfs:spl_free_set_pressure:entry
/arg0 != 0/
{
	@n[probefunc, stack()] = count();
	@b[probefunc, stack()] = avg((int64_t)arg0);
	@t[probefunc] = count();
}
fbt:org.openzfsonosx.zfs:kmem_depot_ws_reap:entry { self->t = vtimestamp; }
fbt:org.openzfsonosx.zfs:kmem_depot_ws_reap:return
/self->t/
{
	@t["kmem_depot_ws_reap"] = count();
	@cpu["kmem_depot_ws_reap, CPU ms"] = sum((vtimestamp - self->t) / 1000);
	self->t = 0;
}
dtrace:::END
{
	printa("%s: %@d\n", @t);
	normalize(@cpu, 1000);
	printa("%s: %@d\n", @cpu);
	printa("\n%s: %@d times, %@d bytes on average%k", @n, @b);
}
