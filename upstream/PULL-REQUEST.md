# macOS: give memory back to XNU promptly, and don't wait for it when freeing

This is about the old problem of ZFS dragging the whole Mac down when memory
runs short. The ARC isn't the main culprit: it shrinks within seconds. The
memory then sits in kmem's magazines, which are only emptied every 15 seconds,
and sparingly.

## The commits

1. **Reap kmem caches sooner while XNU reports pressure.** A reap every second
   instead of every 15, and it takes the depot's working set too. Without
   pressure, only a check once a second for 15 seconds after each reap is new.
2. **Don't let VM_NOSLEEP imports wait for pages in XNU.** `IOMallocAligned()`
   waits when XNU has no free pages. `kmem_cache_free()` can end up there when
   it needs an empty magazine, so freeing memory waits for free memory.
   NOSLEEP requests now fail instead while XNU wants pages, and the callers
   already cope with that.
3. **Don't leave kmem timeouts running after unload.** A separate, older race,
   found while testing the first two.

## Results

macOS 27.3.1 in an 8 GiB VM with 4 CPUs. Four programs each take 2.5 GB at
once, for a minute. Three runs of each:

| | before | with these commits |
|---|---|---|
| SPL holds less than 1,200 MiB after | 24.1, 27.5, 31.4 s | 4.3, 5.9, 6.1 s |
| SPL holds, 25 to 60 s in | 714 to 896 MiB | 377 to 400 MiB |
| Longest stall of the whole system | 5.3, 10.0, 17.1 s | 3.4, 5.6, 5.7 s |
| Slowest small write and sync | 3.5, 10.1, 15.0 s | 2.8, 4.6, 5.0 s |

macOS pauses in this test without ZFS too: 4.1 and 4.4 s with the pool idle, and
5.7 and 11.5 s with the same files on APFS.

Copying files, with ZFS allowed half of RAM as before October 2026: XNU's
pressure level was raised 12% of the time before (one run), and 1% to 2% with
these commits (three runs, two with logging added). With today's 26% it was never raised.

**The cost:** under steadier pressure (`memory_pressure` held at critical), a
small write and sync gets slower, probably because the magazines have to be
refilled. The medians of three runs were 0.24, 0.46 and 0.53 s before, and 0.64,
0.84 and 1.48 s with the change. Reaping only what has been idle for a second
costs less there (0.40 and 0.42 s in two runs) and gives memory back about as
soon (5.4 to 6.3 s in the test above), but its stalls were longer, up to 8.2 s. I
can switch to that if you prefer it.

## What this doesn't show

- The deadlock that commit 2 prevents has only been seen in a userspace build of
  the allocator, with an `IOMallocAligned()` that waits as XNU's does. There,
  every thread stops. On the real kernel no run hung, before or after. But the
  path is used: in one run, 53,463 such requests were refused within half a
  second, with XNU down to its reserve of free pages.
- It isn't a fix for the GUI stall that users report during big copies. We
  couldn't reproduce that. On Intel, where unmapping kernel memory interrupts
  the other CPUs, returning memory sooner might even make it worse. Untested.
- The unload race was also found in userspace: 7 crashes in 98 runs with the
  timers sped up, and none in 62 with the fix. It hasn't been tried on a real
  kernel.
- It's one VM, with the pool in a file on APFS, and few runs. Stalls vary a lot
  from run to run. No long runs, no real disks, and no speed test without
  pressure on a real kernel. In userspace the cost without pressure was about 1%.
- The table is from these exact commits. Two of the three slower-write runs, and
  the 53,463 refusals, are from a build just before some last changes: a check
  for unloading, two relaxed assertions, and commit 3.

## How to check it

- `kstat.spl.misc.spl_misc.spl_xnu_nosleep_refused` counts the requests commit 2
  refused.
- To see commit 1 work: fill the ARC, run `memory_pressure -l critical`, and
  watch `kstat.spl.misc.spl_misc.os_mem_alloc`. It should drop within
  about 7 seconds, not 15 to 30.
- The simulator, the VM scripts and the numbers come with this, in the bundle.
  Its README says how to try a change, and `docs/FINDINGS.md` has the rest.

Claude (Anthropic's AI) helped with the analysis, the code and the tests.
