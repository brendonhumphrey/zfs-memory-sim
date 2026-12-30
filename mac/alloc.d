#!/usr/sbin/dtrace -s
/*
 * Times the SPL's calls into XNU by size, and counts sleeps for a page under
 * them.  Run as root, with DTrace allowed.  Prints on exit.
 *
 * osif_*: the shared map, IOMallocAligned.  abd_data_*: the private map,
 * IOMallocData, with the SPL's own throttle included.  The times include
 * DTrace's cost, which the "null" rows show: spl_use_iomallocdata() does
 * almost nothing.  cpu_*: without the time spent asleep or preempted, but
 * with spinning for a lock.
 */
#pragma D option quiet
#pragma D option dynvarsize=32m
#pragma D option aggsize=8m

fbt:org.openzfsonosx.zfs:osif_malloc:entry { self->sz = arg0; self->v = vtimestamp; self->t = timestamp; }
fbt:org.openzfsonosx.zfs:osif_free:entry { self->sz = arg1; self->v = vtimestamp; self->t = timestamp; }
fbt:org.openzfsonosx.zfs:abd_data_import:entry { self->dsz = arg1; self->dv = vtimestamp; self->dt = timestamp; }
fbt:org.openzfsonosx.zfs:abd_data_release:entry { self->dsz = arg2; self->dv = vtimestamp; self->dt = timestamp; }

fbt:org.openzfsonosx.zfs:osif_malloc:return, fbt:org.openzfsonosx.zfs:osif_free:return
/self->t/
{
	this->ns = timestamp - self->t; this->cpu = vtimestamp - self->v;
	@c[probefunc, self->sz] = avg(this->cpu);
	@l[probefunc, self->sz] = min(this->cpu);
	@n[probefunc, self->sz] = count();
	@a[probefunc, self->sz] = avg(this->ns);
	@x[probefunc, self->sz] = max(this->ns);
	@q[probefunc, self->sz] = quantize(this->ns);
	self->t = 0; self->sz = 0;
}
fbt:org.openzfsonosx.zfs:abd_data_import:return, fbt:org.openzfsonosx.zfs:abd_data_release:return
/self->dt/
{
	this->ns = timestamp - self->dt; this->cpu = vtimestamp - self->dv;
	@c[probefunc, self->dsz] = avg(this->cpu);
	@l[probefunc, self->dsz] = min(this->cpu);
	@n[probefunc, self->dsz] = count();
	@a[probefunc, self->dsz] = avg(this->ns);
	@x[probefunc, self->dsz] = max(this->ns);
	@q[probefunc, self->dsz] = quantize(this->ns);
	self->dt = 0; self->dsz = 0;
}
fbt:org.openzfsonosx.zfs:spl_use_iomallocdata:entry { self->nv = vtimestamp; self->nt = timestamp; }
fbt:org.openzfsonosx.zfs:spl_use_iomallocdata:return
/self->nt/
{
	@n["null", 0] = count();
	@a["null", 0] = avg(timestamp - self->nt);
	@x["null", 0] = max(timestamp - self->nt);
	@c["null", 0] = avg(vtimestamp - self->nv);
	@l["null", 0] = min(vtimestamp - self->nv);
	self->nt = 0;
}

fbt:mach_kernel:vm_page_wait:entry
{
	@w[self->t || self->dt ? "vm_page_wait under an SPL call" :
	    "vm_page_wait elsewhere"] = count();
}
fbt:org.openzfsonosx.zfs:kmem_reap:entry { @w["kmem_reap"] = count(); }

dtrace:::END
{
	printf("func,bytes,count,mean_ns,max_ns,cpu_mean_ns,cpu_min_ns\n");
	printa("%s,%d,%@d,%@d,%@d,%@d,%@d\n", @n, @a, @x, @c, @l);
	printf("\n");
	printa("%s: %@d\n", @w);
	printf("\n");
	printa(@q);
}
