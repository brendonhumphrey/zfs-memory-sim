# ZFS and memory pressure on macOS: what we found

For Lundman and Sean. Against `openzfs-fork` `development` at `db8b02fcd`, in
macOS 27.3.1 on an 8 GiB, 4-CPU VM, in the simulator, and by reading
xnu-12377.121.6 (the newest published; the VM runs a later one).

**The stall that users report, with the whole GUI gone during a big rsync, has
not been reproduced.** What follows was found while looking for it.

## In short

1. **The ARC lets go within seconds; kmem's magazines don't.** Memory comes
   back some 20 s later. Fixed in `upstream/`, first commit.
2. **Freeing memory can wait for memory.** Second commit.
3. **A kmem timeout can outlive the kext.** Third commit.
4. **A pressure request is multiplied by 16 twice.** Small fix, ready but not in
   the commits.
5. **`arc_reclaim_thread()` empties the ARC when XNU wants almost nothing.** Not
   fixed: our two attempts failed. We'd like your view on this one.

## 1. Magazines keep what the ARC evicted

Four programs take 2.5 GB each, over and over for a minute. Three runs each:

| | unpatched | with the commits |
|---|---|---|
| ZFS holds under 1,200 MiB after | 24.1, 27.5, 31.4 s | 4.3, 5.9, 6.1 s |
| ZFS holds, 25 to 60 s in | 714 to 896 MiB | 377 to 400 MiB |
| longest pause of the system | 5.3, 10.0, 17.1 s | 3.4, 5.6, 5.7 s |

macOS pauses in this test anyway: 4.1 and 4.4 s with ZFS idle, and 5.7 and
11.5 s with the same files on APFS. So ZFS lengthens these pauses; it isn't
their only cause. In the pauses, the heartbeat program was waiting for a free
page or for a CPU, and never in ZFS.

Copying files with ZFS allowed half of RAM, XNU's pressure level was raised for
12% of the time unpatched (one run), and 1% to 2% with the commits (three runs,
two of them with logging added).

**Cost:** under steady pressure a small write and sync took longer: medians of
0.24, 0.46 and 0.53 s before, 0.64, 0.84 and 1.48 s after.

**A gap:** `kmem_xnu_pressure()` looks only at the level. During a sudden
shortage XNU can want 3,100 pages, which is all it ever asks for, with the level
still normal. It should probably act on a large `spl_vm_pages_wanted` too.
Untested.

**A worry on Intel:** there, unmapping kernel memory interrupts every CPU that's
in the kernel, and waits. Returning memory sooner may cost more than it does on
Apple silicon. We have no Intel test.

## 2. NOSLEEP can sleep

`IOMallocAligned()` waits inside XNU when there are no free pages above the
reserve. `kmem_cache_free()` can get there, for an empty magazine. In the
simulator with every page taken, all threads then stop for good. We haven't
seen that on the real kernel, but the path is used: one run refused 53,463 such
requests in half a second, with XNU down to its reserve.

## 3. Unload

A task still queued on `kmem_taskq` can start a timeout after they've all been
cancelled. With the timers sped up in userspace, 7 of 98 runs crashed at
teardown, and none of 62 with the fix.

## 4. Sixteen times sixteen

In `spl_free_thread()`, when XNU wants 1,024 pages or more, `bminus` is already
16 times what it wants. Then `-16LL * new_spl_free` is sent to the ARC, not the
`new_p` that was worked out just above. It's in every release we checked from
spl 1.6.0 (2016), and not in 1.5.x.

Logged in the VM, with 3,100 pages (48 MiB) wanted and a 2,202 MiB ARC: for
about 2.5 s the requests were *negative*, which cancels them, then one asked for
15,495 MiB. `patches/9b-pressure-once-clean.patch` sends `new_p`, and applies
on top of the commits. A version with logging ran in the VM without trouble. It
doesn't cure the next one.

## 5. The ARC empties itself

While files are being copied, the ARC drops from 1 or 2 GiB to about 80 MiB in a
few seconds, several times in a run:

- Every pass of `arc_reclaim_thread()` with `arc_available_memory()` below 0
  cuts the target by at least `arc_sys_free` plus 1/128 of the ARC, about 40 MiB
  here. It then goes round again without waiting for the last cut to show.
- At XNU's first raised level, `spl_free` starts from -2 times what XNU wants. If
  that's nothing, it's 0, and less `arc_sys_free` that's below 0.
- XNU's level lingers. It rises when less than half of the memory that isn't
  wired is uncompressed, and falls only above 60%. ZFS giving memory back
  doesn't change that at once.

Logged: 24 cuts, from 1,358 to 120 MiB, with XNU wanting 0 pages. Another time 48
cuts, 1,771 MiB, with 18 to 179 pages wanted (up to 3 MiB). Nothing else cuts the
ARC to speak of.

The shared `arc_reap_cb()` waits a second between cuts to avoid this. What we tried:

| | in the VM |
|---|---|
| `10-pace-cuts`: wait a second here too | still collapsed, to 83 MiB; level raised 3% of the time |
| `12-hold-still`: neither grow nor shrink when nothing is wanted | still collapsed, to 72 MiB; raised 3% to 4% |
| neither, with the commits | raised 1% to 2% |

We measured no harm from the collapses themselves: no stall, and throughput much
the same. But it's a cache thrown away over a few megabytes. We think the
loop needs rethinking, not another patch: one cut in proportion to what XNU
wants, then wait to see what comes back.

## The stall we're after

What we know from users: heavy file activity, usually real disks and raidz, 32 GB or
more, everything frozen, recovers in the end. Capping the ARC cures it (openzfsonosx.org
forum, posts 7391 from 2016 and 13071 from 2025, the latter on an M2).

Our copy tests never got there: the worst frame was 246 ms, once. But the VM has
no real disks, no Intel CPU and no GUI of its own, and the current 26% limit
(55edf8094) may already prevent it, being an ARC cap in effect. Its cost is cache,
on every Mac.

What would settle it is a capture from a Mac while it's stalled: `spindump`,
`vm_stat 1`, and `sysctl kstat.spl.misc.spl_misc kstat.zfs.misc.arcstats`.

## How far to trust this

One VM, 8 GiB, the pool in files on APFS, few runs of each, no long ones.
Pauses vary a lot from run to run. The simulator's match and its misses are in the
README. The commits were tested as they are here for section 1's first table; the
copying runs had ZFS's limit raised to half of RAM.

## Seen in the source, not tested

- The low-memory hold on `recent_lowmem` looks inverted. Simply turning it round
  would latch it on.
- `new_p` can double until it overflows.
- `spl_xat_lastalloc` and `spl_xat_lastfree` are in one clock and compared with
  another, so the "equilibrium" test doesn't do what it says. Correcting the
  units alone changed nothing useful in the simulator.
