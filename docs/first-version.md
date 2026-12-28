> The README of the simulator's first version, kept for its results. It had a
> stand-in for the ARC's reclaim thread (`-O` brings that back) and a much
> simpler XNU. Its last section is out of date: the kexts have since run in a
> VM. See `FINDINGS.md`.

# splbench

Runs the macOS SPL's memory allocator (kmem and vmem from
`openzfsonosx/openzfs-fork`) as an ordinary program, under loads shaped like
ZFS's. `spl-kmem.c`, `spl-vmem.c`, `spl-seg_kmem.c`, `spl-list.c` and `avl.c`
are compiled unmodified; everything beneath them is a stand-in.

    make                             # clones the fork if it isn't there
    ./build/splbench swing           # ABD chunks in IOMallocData (macOS 15+)
    ./build/splbench-legacy swing    # ABD chunks in the bucket heap (older)
    ./build/splbench -h              # options

To try a change, edit the copy in `openzfs-fork/`, or point `make SPL=/path` at
another checkout, and run `make` again.

## Loads

| Load | What it does |
|---|---|
| `arc` | Readers fill a small ARC with 16K chunks and zio buffers, and evict |
| `txg` | 64 MiB of dirty buffers builds up, then is freed at once |
| `vnode` | 40,000 znode, dnode, dbuf and SA sets appear, then 95% go |
| `mixed` | All three |
| `swing` | `mixed`, with the ARC flushed to a quarter and refilled every second |
| `pressure` | `mixed`, with another program taking most of the free memory |
| `squeeze` | `mixed`, then another program takes a fixed amount and keeps it: how long until the allocator has given enough back? `-P` makes XNU raise its pressure level without wanting pages |
| `frag` | Not ZFS-like: random sizes and lifetimes straight at vmem's bucket heap |

Seeds (`-s`) fix each thread's choices, not how the threads interleave, so
repeat runs are alike rather than identical. Every buffer is stamped when it's
allocated and checked when it's freed; a mismatch stops the run.

## Reading the output

- **latency**: each kmem (or, for `frag`, vmem) call, timed by the caller.
  Percentiles are accurate to about 12%, and the clock's own step is about
  42 ns, so treat values under 100 ns as "fast".
- **lock hold**: how long each arena's `vm_lock` was held, and how long threads
  queued for it. Arenas with under 1,000 holds are left out.
- **XNU**: calls into the simulated kernel, and time under its map lock.
- **average MiB**: where the memory is: live objects, full magazines in the
  depot, and buffers free inside partly used slabs.
- **free-list steps**: list entries walked by
  `vmem_freelist_insert_sort_by_time()`, bounded by `-W` (`spl_frag_max_walk`).

## What isn't real

- **XNU's costs are guesses.** `-x` sets them. The default is 2 µs a call plus
  300 ns a page to allocate and 500 ns to free, under one lock. Compare two
  allocator versions with it; don't quote its absolute times. Measuring
  `IOMallocAligned` in a real kernel is what a VM would be for.
- Pages are always 16K, and the caches' object sizes are close to ZFS's rather
  than exact.
- The ARC is a list with ZFS's reaction to SPL's pressure signals, run every
  500 ms (`-R`). The real one can also be signalled, repeats at once while it's
  making progress, and backs off before growing again. (The `swing` figures
  below were taken with 10 ms passes and a gentler shrink.)
- The 15-second maintenance timers run 15 times faster (`-T`), so that a short
  run includes some. That also shortens how long magazines count as in use;
  `-T 1` restores the real interval.
- Threads can be preempted anywhere, including where a kernel thread wouldn't.
- `OSKernelStackRemaining()` always reports plenty. `-L` makes a fraction of
  calls report too little, to exercise vmem's worker-thread path.

## Checks

    make SAN=thread      # build-thread/
    make SAN=address     # build-address/
    make DEBUG=1         # build-debug/, with the allocator's ASSERTs on

`tools/check.sh` builds and runs all three. As of the first version:
AddressSanitizer and the ASSERT builds pass, and no buffer has been corrupted.
AddressSanitizer sees only the harness's own mallocs, not overruns inside the
allocator's slabs. ThreadSanitizer reports 388 data races. The five looked at
were statistics read without a lock, plus `cache_color` in
`kmem_slab_create()`, which is updated without one; the rest are unsorted.

Some runs end with 262,140 KiB still counted by XNU after teardown. That's the
size of the span behind vmem's 128 MiB reserve. The cause isn't known yet.

## First results (M2, 8 cores, simulated 8 GiB, guessed XNU costs)

`tools/walk.sh`, three seeds, `frag` with two threads, means:

| `spl_frag_max_walk` | calls/s | bucket heap lock hold, mean / p99 | time queued for it, 3 s | memory held |
|---|---|---|---|---|
| 0 | 346,000 | 32 ns / 0.2 µs | 2 ms | 782 MiB |
| 10 | 343,000 | 47 ns / 0.3 µs | 3 ms | 780 MiB |
| 100 | 324,000 | 136 ns / 1.9 µs | 8 ms | 777 MiB |
| 1000 (default) | 273,000 | 571 ns / 10.2 µs | 721 ms | 764 MiB |

Call latency at p99 goes the other way (about 92 µs at 0, 60 µs at 1000). The
likely reason is that threads held up at the arena lock queue less at the
simulated XNU map lock, so it depends on the guessed costs.

Under `swing` the walk makes no measurable difference: the free lists stay
short, and there were under 100 steps in 4 seconds.

Where `swing -M 90` keeps its memory, on average over 16 seconds (one run each):

| Maintenance interval | live objects | idle in the depot | free inside slabs |
|---|---|---|---|
| 15 s, the real one (`-T 1`) | 735 MiB | 1,208 MiB | 3 MiB |
| 1 s (`-T 15`, the default) | 746 MiB | 888 MiB | 43 MiB |
| 0.25 s (`-T 60`) | 733 MiB | 471 MiB | 44 MiB |

So under this load the memory that isn't returned is in kmem's magazines, not
in fragmented slabs or vmem. `kmem_reap()` throttles itself to one pass per
interval, and spares whatever the depot used in the last one. `swing` repeats
every second, which is hard on that rule; a slower cycle would return more.

## Pressure signals and reaping

`patches/` has three patches against the pinned commit; apply them in order.

1. `1-pressure-signal.patch`: compares `spl_xat_lastalloc`/`lastfree` in
   seconds on their own clock, turns the "equilibrium" test the right way
   round, and stops either from cancelling low memory that XNU reported.
2. `2-pressure-reap.patch`: while XNU reports pressure, reaps every second
   rather than every 15, and lets the depot give up its working set. It still
   goes through `kmem_reaping` and the one `kmem_taskq` thread.
3. `3-keep-shrinking.patch`: keeps `spl_free` negative for as long as XNU
   reports any pressure, so the ARC goes on shrinking, down to its minimum,
   even when XNU wants no pages.

`trace.patch` adds the counters `squeeze` prints. To test a version, patch a
copy of the fork and `make SPL=variants/x NAME=x build-x/splbench`, then
`tools/squeeze.sh x SEED [-P]`.

`squeeze -T 1 -M 90`, 1,400 MiB held at the start, two seeds each, 9 seconds:

| Version | XNU wants pages | XNU only raises its level |
|---|---|---|
| Unpatched | ARC 1053 to 131 MiB, nothing returned | ARC stays at 1053, nothing returned |
| 1 alone | ARC to 131, nothing returned | ARC to about 240, nothing returned |
| 2 alone | relieved in 2.2 to 2.9 s | ARC stays at 1053, nothing returned |
| 1 and 2 | relieved in 2.1 to 2.6 s | partial: see below |

Unpatched, every low-memory signal was cancelled. Correcting only the units
changed nothing: the equilibrium test then cancelled them all instead.

With patches 1 and 2 and only the level raised, some memory came back and then
it stalled: at XNU's first level with no pages wanted, `spl_free` can come out
at zero, and the ARC shrinks only when it's negative. Patch 3 fixes that. Over
20 seconds and six seeds:

| Version | relieved | time | held at the end |
|---|---|---|---|
| 1 and 2 | 0 of 6 | | 1,137 to 1,231 MiB |
| 1, 2 and 3 | 6 of 6 | 7.2 to 14.9 s | 942 to 1,003 MiB |

When XNU does want pages, patch 3 makes no difference: about 2.6 s with or
without it, five seeds each, side by side. An earlier set of three took 4.0 to
4.4 s; why isn't known.

The cost of patch 3 is cache: a Mac that sits at the first level for a long
time will have its ARC held near the minimum.

Without pressure (`mixed -T 1`), the patched versions are about 1% slower than
the unpatched one. It comes with patch 2, which does almost nothing in such a
run, so it may be the compiler's code layout; that hasn't been confirmed.
Compare versions at `-T 1`: patch 2 times its 15 seconds on the real clock, so
`-T 15` makes the unpatched code reap more often than the patched.

## The VM can't load a kext as it stands (27 December 2026)

Tried with a macOS 27.3 guest, SIP off and kernel extensions allowed. Approving
`zfs.kext` leads to a restart, and then to the same approval again, for ever.
The guest's log shows why:

- `kcgend` validates the kext and builds the auxiliary collection successfully.
- Signing it into the boot policy fails: `bootpolicy_create_linked_manifest:
  exit: ACM (7)`, then `bless2_install_custom_obj() failed: 103`.
- The guest's `AppleVPBootPolicy` logs `consuming kcOS auth token is not
  supported from AP`.

So the kext links against this kernel, but has never run. The limit is in
Apple's virtual platform. `openzfsonosx/vz-kext-loader` works around it by
patching the guest's boot chain, and needs SIP and Authenticated Root off on the
host as well. The guest scripts, `vm/guest/load.sh` and `pressure.sh`, don't
depend on the VM apart from `load.sh`'s check that it's in one.
