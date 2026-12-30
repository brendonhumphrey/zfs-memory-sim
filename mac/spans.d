#!/usr/sbin/dtrace -s
/*
 * Every ABD chunk's life in one in 16 of the megabytes they're in, for
 * tools/spans.py.  Not one in 16 of the 64K spans: those aren't aligned to 64K.
 * Lines: microseconds, event, address.  A: allocated, with who asked (1 the ARC
 * for a read, 2 the ARC for a write, 0 anything else), the size of its ABD and
 * the ARC header.  F: freed, to a magazine or the arena.  S: given back to the
 * arena.  I: span taken from macOS.  R: span returned.  T: the time of day, us.
 */
#pragma D option quiet
#pragma D option bufsize=4m
#pragma D option switchrate=10hz
#pragma D option dynvarsize=64m
#pragma D option cleanrate=300hz

uint64_t chunk;
self int in, a, d, w, who;
self uint64_t size, hdr;

/* The chunk cache is the one abd_free_chunks() frees to. */
fbt:org.openzfsonosx.zfs:abd_free_chunks:entry /chunk == 0/ { self->in = 1; }
fbt:org.openzfsonosx.zfs:abd_free_chunks:return /self->in/ { self->in = 0; }
fbt:org.openzfsonosx.zfs:kmem_cache_free:entry
/chunk == 0 && self->in/ { chunk = arg0; }

fbt:org.openzfsonosx.zfs:abd_alloc:entry { self->size = arg0; }
fbt:org.openzfsonosx.zfs:abd_alloc:return { self->size = 0; }
fbt:org.openzfsonosx.zfs:arc_write_ready:entry { self->w = 1; }
fbt:org.openzfsonosx.zfs:arc_write_ready:return { self->w = 0; }
fbt:org.openzfsonosx.zfs:arc_hdr_alloc_abd:entry
{ self->who = 1 + self->w; self->hdr = arg0; }
fbt:org.openzfsonosx.zfs:arc_hdr_alloc_abd:return { self->who = 0; self->hdr = 0; }

/* A chunk may need a magazine, from another cache, on the way: d counts those. */
fbt:org.openzfsonosx.zfs:kmem_cache_alloc:entry /self->a/ { self->d++; }
fbt:org.openzfsonosx.zfs:kmem_cache_alloc:entry
/!self->a && chunk != 0 && arg0 == chunk/ { self->a = 1; }
fbt:org.openzfsonosx.zfs:kmem_cache_alloc:return
/self->a && !self->d && ((arg1 >> 20) & 15) == 0/
{
	printf("%d A %x %d %d %x\n", timestamp / 1000, arg1, self->who,
	    self->size, self->hdr);
}
fbt:org.openzfsonosx.zfs:kmem_cache_alloc:return /self->a && !self->d/ { self->a = 0; }
fbt:org.openzfsonosx.zfs:kmem_cache_alloc:return /self->d/ { self->d--; }

fbt:org.openzfsonosx.zfs:kmem_cache_free:entry
/chunk != 0 && arg0 == chunk && ((arg1 >> 20) & 15) == 0/
{ printf("%d F %x\n", timestamp / 1000, arg1); }
fbt:org.openzfsonosx.zfs:kmem_slab_free:entry
/chunk != 0 && arg0 == chunk && ((arg1 >> 20) & 15) == 0/
{ printf("%d S %x\n", timestamp / 1000, arg1); }

fbt:org.openzfsonosx.zfs:abd_data_import:return
/((arg1 >> 20) & 15) == 0/ { printf("%d I %x\n", timestamp / 1000, arg1); }
fbt:org.openzfsonosx.zfs:abd_data_release:entry
/((arg1 >> 20) & 15) == 0/ { printf("%d R %x\n", timestamp / 1000, arg1); }
tick-1s { printf("%d T %d\n", timestamp / 1000, walltimestamp / 1000); }
