# splbench: ZFS's memory management on macOS, simulated

Runs the macOS port's allocator and ARC reclaim code as an ordinary program,
on a model of the rest of the Mac's memory. For trying changes to kmem, vmem,
`spl_free_thread()` or `arc_reclaim_thread()` in a minute, without a kext.

    make                       # macOS or Linux; clones the fork if need be
    ./build/splbench copy      # copying files; also: freeze, and others below
    ./build/splbench -h        # options
    make INTEL=1               # an Intel Mac: 4K pages, the SPL's x86 code

What we learned with it, and in a real macOS VM: [docs/FINDINGS.md](docs/FINDINGS.md).

## What's real and what isn't

| | |
|---|---|
| **ZFS's own code** | `spl-kmem.c`, `spl-vmem.c`, `spl-seg_kmem.c`, `spl-list.c` and `avl.c`, whole and unmodified. From `arc.c` and `arc_os.c`, the 14 functions that size and shrink the ARC, `arc_reclaim_thread()` included, copied out at build time by `tools/arc-extract.sh` |
| **Modelled on XNU's source** | free-page target and reserve, waiting for a page, taking file cache, compressing, swapping, the pressure level (`sim/xnu_vm.c`) |
| **Speeds measured in a VM** | compressor and swap; how well data compresses |
| **Made up** | the ARC's lists (one, oldest first), what the loads do, what a call into XNU costs on Apple silicon (`-x`); on Intel it was measured |
| **Not there** | CPU time and scheduling, disks, the GUI, Intel's cost of unmapping memory, jetsam |

So use it for where memory goes and when. It can't say how fast anything is, or
whether the GUI will stall.

## Does it match a real Mac?

![The same test in a VM and in the simulator](docs/vm-and-simulator.svg)

macOS 27.3.1, 8 GiB and 4 CPUs, against the simulator with the same settings.
"Raised" is time with XNU's pressure level above normal. "Commits" are the
three in `upstream/`.

| | VM | simulator |
|---|---|---|
| **Copying, ZFS allowed 26% of RAM** (the default) | | |
| most held; time raised | 1,985 MiB; none | 1,975 MiB; none |
| **Copying, ZFS allowed half** | | |
| most in the ARC | 2,247 MiB | 2,210 MiB |
| most held | 2,873 MiB | 3,035 MiB |
| XNU wants pages: how often, median, most | 56%, 236, 517 | 71%, 245, 534 |
| ARC collapses to | about 70 MiB | 120 MiB (its minimum) |
| still held after a collapse for | about 20 s | 20 to 30 s |
| time raised, unpatched | 12% | 64% |
| time raised, with the commits | 1% to 2% | 31% to 38% |
| **`freeze`: other programs take 10 GB, again and again** | | |
| longest pause, no ZFS activity | 4.1, 4.4 s | 4.3, 4.3 s |
| held under 1,200 MiB after, unpatched | 24 to 31 s | 30 s |
| held under 1,200 MiB after, with the commits | 4.3 to 6.1 s | 0.8 s |
| held from 25 s on, unpatched | 714 to 896 MiB | 937 to 947 MiB |
| held from 25 s on, with the commits | 377 to 400 MiB | 608 to 620 MiB |
| longest pause, unpatched | 5.3 to 17.1 s | 4.0 to 4.1 s |
| longest pause, with the commits | 3.4 to 5.7 s | 4.2 s |

These are from before the struct sizes were corrected (see the next section).
With them, one run each way holds at most 2,024 and 3,042 MiB instead of 1,975 and
3,035, and the level is raised for the same time.

Nothing in ZFS's code was adjusted to get this. The model of XNU was, once: it
first refilled free memory as soon as it dropped, and the VM showed that XNU
lets it fall about 500 pages first. The rate of copying (`-C 300`) and the
memory other programs use (`-A`) were chosen to suit the VM.

**Where it's wrong:**
- Time at a raised level is several times too long, though it falls by about
  half with the commits. Compare versions; don't quote it.
- With the commits, the ARC collapses to about 820 MiB. In the VM it still
  went to about 70.
- It gives no longer pause with ZFS than without. In the VM the unpatched
  pauses were longer. CPU contention, which isn't modelled, is one possible
  reason.
- We tried two more fixes that failed in the VM. It would have warned us off
  `patches/12-hold-still` (no better), but not `patches/10-pace-cuts`: here that
  stops the collapses, and in the VM it didn't.

## Against a real Mac's IO

A Mac mini (2018, 6-core i7, 16 GB, macOS 15.8.5) with the unpatched kext at
`f32ce21fb` and a pool on a USB SSD, against `make INTEL=1` on the same Mac.
`mac/load.sh` writes 6 GiB, reads it back, makes 30,000 small files and deletes
everything; the `files` load does the same here. No memory pressure in either.

| | mini, three runs | simulator, two seeds |
|---|---|---|
| most in the ARC | 2,676 to 2,690 MiB | 2,738 and 2,737 MiB |
| most in the private map (`IOMallocData`) | 2,517 to 2,574 MiB | 2,444 and 2,442 MiB |
| most in the shared map (`IOMallocAligned`) | 890 to 1,107 MiB | 797 and 798 MiB |
| held under 1 GiB, after the ARC emptied | 21.9 and 27.3 s | 28.6 and 28.6 s |
| one-second waits in `abd_data_throttle()` | 6, 3 and 0 | none |

- **Good:** the ARC, ABD memory, and how long the magazines keep it once the ARC
  lets go.
- **Still low:** the shared map, by 10% to 30%. The simulator has the ARC's
  linear copies (dirty data and the dbuf cache, sized by ZFS's own rules) and
  the per-file structs, at the sizes the kext reports. It doesn't have ZFS's
  hundred or so smaller caches.
- The mini reaches the private map's 110% ceiling (2,574 MiB), where
  `abd_data_throttle()` waits; on Intel the simulator stops just short of it.
- XNU's costs hardly matter to where memory goes. Before the linear copies were
  added, four times the measured costs moved the drain from 28 to 33.5 s, and
  the old guesses to 26.6 s (`results/mac/sim/first`).

A 64K span costs about 50 to 63 us of CPU to get from `IOMallocData` and 63 to
74 us to give back (`mac/alloc.d`, two runs). The old guesses were 7 and 10.

The load is for a Mac kept awake: `caffeinate -i` lets one that nobody is using
fall asleep in the middle of a run, which looks like very slow IO. `load.sh`
checks for it.

    sudo mac/load.sh OUTDIR [trace]     # needs the kext, a pool called spltest,
    tools/real.py OUTDIR                # and tools/record.c built as mac/record

## Memory pressure on the same Mac

`mac/pressure.sh` keeps the pool busy, reading and writing, while four programs
take 10, 14 or 20 GB between them and let go, two or three times over. The
`freeze` load does the same here (`-m 16 -A 1360,2170,2140 -C 85 -j 2 -w 75
-E 612,165,1.85 -N 14000,3,3`; `-E` is explained in the next section). Runs: 10 GB
twice, 14 GB four times, 20 GB once on the mini; one, two and one in the
simulator. Nothing panicked, and the pool stayed healthy.

| | mini | simulator |
|---|---|---|
| ARC falls to | 121 to 123 MiB | 45 to 61 MiB |
| most pages XNU wants | 3,320 to 3,405 | 3,082 to 3,099 |
| from the ARC's collapse until held is under 2,500 MiB: 10 GB | 15.4, 20.2 s | 26.4 s |
| the same, 14 GB | 26.6 to 28.0 s | 30.2, 29.2 s |
| the same, 20 GB | 29.7 s | 26.6 s |
| time at a raised level: 10 GB | 14.0, 11.7 s | 13.8 s |
| the same, 14 GB | 18.7 to 21.9 s | 24.5, 24.2 s |
| the same, 20 GB | 21.1 s | 27.5 s |
| longest pause | 1.4 to 1.7 s | 5.3 to 5.7 s |

**Where the memory is** (14 GB, MiB, `tools/where.py`):

| | held | ARC | in magazines | free inside slabs | free in ABD spans |
|---|---|---|---|---|---|
| 8 s into the squeeze | 3,147 | 210 | 2,662 | 5 | 0 |
| 28 s | 3,131 | 344 | 2,503 | 7 | 0 |
| just after memory went back | 2,240 | 323 | 284 | 19 | 1,362 |

- First it's **return**. The ARC empties at once, but the chunks stay in the
  magazines for 15 to 30 s, while the Mac swaps out 1 to 24 GiB.
- Then it's **fragmentation in vmem**. When the magazines do empty, over 80% of
  the arena's 64K spans is free, but a span can't go back while any chunk in it
  is in use, or idle in a magazine. That lasted about 10 s, until the ARC grew into them again.
  In all seven runs the private map stayed at 1,015 to 1,657 MiB with 180 to 360
  in the ARC; the free part was measured in one of them.
- Few of the waits for a page are the SPL's own: 83 `vm_page_wait()` calls under
  its calls into XNU, and 197,530 elsewhere (one run, `mac/alloc.d`).

The simulator is good for the collapse, how long the memory is stuck, and time at a
raised level. The ARC falls further than it should, because `-E` goes on truncating
its file at the same rate under pressure, and the pauses are three to four times too
long. No run was made without ZFS, so the mini's pauses can't be
blamed on it.

![First the magazines hold it, then fragmented spans do](docs/observations/2-where-the-memory-is.png)

    sudo mac/pressure.sh OUTDIR MIB ROUNDS HOLD_S [trace]   # and mac/hog
    tools/pressure.py [-s] OUTDIR

## Reaping sooner on the same Mac

`kmem_reap_interval` is 15 s, and a magazine goes back once it has been idle for
a whole interval, so memory takes one to two of them to leave.
`patches/14-reap-interval.patch` makes it a kstat, `kmem_reap_interval_ms` (500 to
60,000), and counts the bytes returned. The kext is `f32ce21fb` with only that.
14 GB of pressure, two runs each; and the same IO with no pressure, five each.

![Memory held and the ARC at 15, 5 and 1 s](docs/observations/1-reap-interval.png)

| | 15 s | 5 s | 1 s |
|---|---|---|---|
| **14 GB taken three times** | | | |
| from the ARC's collapse until 500 MiB is back | 16.7, 26.9 s | 7.8, 8.2 s | 1.6, 2.1 s |
| least held | 2,517, 2,533 MiB | 1,057, 1,231 MiB | 819, 760 MiB |
| swapped out | 17.6, 13.5 GB | 10.1, 9.6 GB | 9.3, 8.3 GB |
| time at a raised level | 17.8, 17.9 s | 16.1, 16.3 s | 15.5, 15.6 s |
| longest pause | 1.6, 1.6 s | 1.6, 1.8 s | 1.8, 1.9 s |
| **No pressure** | | | |
| ARC, on average | 2,399 to 2,513 MiB | 2,298 to 2,515 MiB | 1,634 to 2,063 MiB |
| `kernel_task` CPU, two runs | 37.4, 38.4 s | 38.5, 42.7 s | 44.0, 46.7 s |

- **5 s gets most of the gain for little cost.** 1 s costs about a fifth more
  kernel CPU, and a fifth to a third of the ARC when nobody wants the memory.
- It doesn't shorten the pauses, and it leaves the fragmentation: just after the
  magazines emptied, 1,462 MiB (5 s) and 988 (1 s) of the ABD arena was free but
  couldn't go back.
- **Why the ARC shrinks at 1 s.** ABD memory sits at the private map's
  limit (2,340 MiB) in ordinary use, and above it `abd_data_release()` calls
  `spl_free_set_pressure_additive()` for each span it frees. So reaping asks the
  ARC to shrink: 2,016 of 5,800 such requests came from the reaper at 1 s, 8 of
  2,658 at 5 s and none at 15 s (`mac/reduce.d`). `arc_reduce_target_size()`
  then cuts the target to the ARC's present size, however little was asked for.
  Without that call it doesn't happen: see below.
- The reads were sequential and larger than the ARC, so hit rates (74% to 76%)
  say nothing about what a smaller ARC costs a real workload.

**The simulator** first missed the smaller ARC at 1 s (2,622 MiB against 2,640 at
15 s), so it would have passed 1 s as safe. Its load never deleted anything. On the
mini `dd` keeps truncating a 1 GiB file and writing it again: in 119 dips the ARC lost
612 MiB (the median) about every 6.0 s, regained some 85 MiB/s for almost 2 s, and
then about 250. A request to shrink that arrives in a dip cuts the target to the
dipped size. `-E 612,165,1.85` with `-C 85` is that, from those measurements alone.
The magazines must also have reached their size first, as enlarging them empties them:
hence `-w 75`.

| | mini | simulator, before | with `-E` |
|---|---|---|---|
| ARC with no pressure: 15 s | 2,399 to 2,513 MiB | 2,640 | 2,417, 2,544 |
| the same, 5 s | 2,298 to 2,515 MiB | 2,622 | 2,466 |
| the same, 1 s | 1,634 to 2,063 MiB | 2,622 | 1,987, 1,866 |
| the same, 1 s without the request (`-S`, below) | 2,491, 2,493 MiB | | 2,349, 2,356 |
| 14 GB: until 500 MiB is back, 15 s | 16.7, 26.9 s | 13.9 | 29.5, 28.2 |
| the same, 5 s | 7.8, 8.2 s | 2.8 | 5.6, 10.2 |
| the same, 1 s | 1.6, 2.1 s | 1.5 | 3.3, 4.8 |
| 14 GB: least held, 15 s | 2,517, 2,533 MiB | 1,423 | 1,496, 1,388 |
| the same, 1 s | 819, 760 MiB | 1,298 | 1,092, 1,196 |
| 14 GB: swapped out, 15 s | 17.6, 13.5 GB | 11.6 | 13.7, 13.6 |
| the same, 1 s | 9.3, 8.3 GB | 9.2 | 8.9, 9.6 |

Memory now goes back too slowly at 1 s, and at 15 s too much of it still goes. Two of
the 13 simulated runs at 1 s crashed at teardown, after writing their results, on the
timer in section 3 of [docs/FINDINGS.md](docs/FINDINGS.md).

    make INTEL=1 SPL=variants/release NAME=release
    build-intel-release/splbench -m 16 -A 1360,2170,2140 -C 85 -j 2 -w 75 -t 60 \
        -E 612,165,1.85 -I 1000 [-S] -G calm.csv copy   # or -N 14000,3,3 ... freeze
    tools/simcourse.py calm.csv

### Without the request on release

`patches/15-release-pressure.patch`, on top of 14, makes that call a kstat,
`abd_release_pressure`: 1 as now, 0 to leave it out. Same kext, same boot, by
turns, all at 1 s:

![The ARC with no pressure, with and without the call](docs/observations/3-arc-without-pressure.png)

| | 1 (as now) | 0 |
|---|---|---|
| ARC with no pressure, on average | 1,661, 2,029 MiB | 2,491, 2,493 MiB |
| `kernel_task` CPU | 46.3, 43.3 s | 44.7, 40.7 s |
| 14 GB: until 500 MiB is back | 2.1, 1.4 s | 1.5, 2.3, 1.9 s |
| 14 GB: least held | 896, 759 MiB | 936, 763, 673 MiB |
| 14 GB: swapped out | 9.9, 9.8 GB | 11.7, 11.0, 10.1 GB |

- The ARC is back to its size at 15 s, and the private map stayed under its
  ceiling with no waits in `abd_data_throttle()`. Imports still ask.
- The extra CPU of reaping every second mostly stays.
- Swapping is probably no different. It fell from run to run whatever the
  setting: 11.7 and 11.0 GB (0), then by turns 9.9 (1), 10.1 (0) and 9.8 (1).
- Not tried: 0 at 5 or 15 s, or for longer than a minute or so.

Set `kmem_reap_interval_ms` with `sysctl`; it takes effect when the timer already
running ends. Restart to change kexts: unloading one with this memory allocator
may leave it half stopped, as it did here.

    make SPL=variants/interval NAME=interval build-interval/splbench
    sudo REAP=5000 mac/pressure.sh OUTDIR 14000 3 3
    tools/intervals.py OUTDIR...
    tools/observations.py   # the graphs, as SVG

## What holds the ABD spans

`mac/spans.d` follows every ABD chunk in one of every 16 megabytes, beside
`mac/pressure.sh`; `tools/spans.py` replays that against the spans. The first run's
trace is kept with the results; the others' were left out for their size. Two runs at 14 GB
and 15 s. No span was ever given back with a chunk in it, as it should be.

| when the most was stuck | run 1 | run 2 |
|---|---|---|
| chunks left in a span, of 16 | 4.0 | 4.5 |
| spans with four chunks or fewer | 65% | 59% |
| spans held only by chunks idle in magazines | 47% | 48% |
| chunks in use that are the ARC's 128K blocks | 97% | 98% |
| age of the chunks in use: median, 95% under | 0.4, 0.7 s | 0.4, 0.7 s |
| chunks in use from before the pressure | 2% | 1% |

- **Nothing old holds them.** The ARC is down to 150 to 250 MiB and turns that over in
  under a second.
- **The same few pages go round.** In the last seconds of the pressure 97.9% to 100% of
  the chunks allocated came from a magazine. In run 1 that was 4,350 traced pages, used
  eight times each in 7 s. They're scattered over the spans, from when the ARC was large,
  and never go back to the arena, which could pack them.
- So grouping chunks by lifetime wouldn't help this load: they're all short-lived. Making
  the reused chunks go back to the arena does: see the next section.
- About three quarters of the traced imports from macOS were given back within 1 ms (9,735
  of 12,880, and 7,668 of 10,335), mostly while the arena was filling. Two threads
  importing at once would do that; the cause wasn't looked into.
- One load, reading and writing large files in sequence. Metadata, or small files that stay
  open, could leave older chunks behind. The traced share of the arena wasn't even: scaled
  up, it's 96% of the real size in run 1 and 56% in run 2, so compare the percentages.

### Sending the chunks back to the arena

The SPL already has a switch for this, off by default:
`kstat.spl.misc.spl_misc.kmem_free_to_slab_when_fragmented`. With it, a chunk freed when
the CPU's magazine is full goes to the arena if at least an eighth of the arena, or 1 GiB,
is free. By turns in one boot, reaping every 15 s:

| | off | on |
|---|---|---|
| **14 GB taken three times** | two runs | three runs, one traced |
| least left in the private map | 593, 879 MiB | 193, 141, 155 MiB |
| the same in the eight earlier runs without it | 1,016 to 2,015 MiB | |
| least held in all | 1,067, 1,344 MiB | 670, 616, 706 MiB |
| from the ARC's collapse until held is under 2,500 MiB | 19.7, 17.2 s | 28.0, 18.8, 27.0 s |
| from the end until the ARC is over 2,400 MiB | 16.6, 23.5 s | 17.8, 19.3, 17.1 s |
| swapped out, without the traced run | 11.8, 17.8 GB | 14.1, 13.1 GB |
| **No pressure** | three runs | three runs |
| ARC, on average | 2,563, 2,559, 2,529 MiB | 2,665, 2,450, 2,637 MiB |
| `kernel_task` CPU | 21.0, 23.8, 22.4 s | 22.7, 22.6, 24.7 s |

- **It frees nearly all of the stuck memory**, down to about what the ARC is using, at no
  cost that shows here.
- **It doesn't make memory go back sooner.** Chunks idle in magazines count as in use, so
  until a reap empties the magazines the arena doesn't look fragmented.
- Threads waited out `abd_data_throttle()` in two calm runs, 8 times with the switch on
  and 29 with it off. Both began with the private map at or near its ceiling (2,554 and
  2,575 MiB) after the files were written, so that isn't the switch's doing. No earlier run
  here did it. Each wait is up to a second.
- Not tried: with a shorter reap interval, small files or metadata, Apple silicon, or for
  longer than a couple of minutes. The switch applies to every cache, not only this one.

### With reaping every 5 s as well

One setting for how long memory waits in the magazines, one for what stays stuck after.
14 GB of pressure (`tools/stuck.py`, timed from the ARC falling under 1,000 MiB):

| | stock: 15 s, off | 15 s, on | 5 s, off | 5 s, on |
|---|---|---|---|---|
| runs, over so many restarts | 4, 2 | 2, 1 | 4, 2 | 3, 1 |
| until 500 MiB is back | 16.9 to 27.7 s | 19.3, 29.2 s | 6.1 to 8.3 s | 0.3, 5.9, 9.5 s |
| held, on average over 25 s | 2,731 to 3,159 MiB | 2,692, 3,087 | 1,846 to 2,218 | 1,309, 1,444, 1,722 |
| least left in the private map | 593 to 2,015 MiB | 193, 141 | 648 to 960 | 53, 172, 126 |
| swapped out | 11.8 to 17.8 GB | 14.1, 13.1 | 8.7 to 10.7 | 6.2, 6.6, 6.8 |
| longest pause | 1.3 to 1.6 s | 1.6, 1.2 | 1.6 to 1.9 | 1.6, 1.6, 1.8 |
| from the end until the ARC is over 2,400 MiB | 9.4 to 23.5 s | 17.8, 19.3 s | 9.7 to 13.1 s | 12.2, 13.3, 11.0 s |
| ARC with no pressure | 2,399 to 2,563 MiB | 2,450 to 2,665 | 2,298 to 2,515 | 2,336, 2,398 |

![Memory held after the ARC collapses, at 15 and 5 s, with the switch off and on](docs/observations/4-reaping-and-the-switch.png)

- **Together they do both**: memory starts to go back in under 10 s, and nearly all of
  it goes. ZFS holds about half as much over those 25 s, and the Mac swaps about half
  as much. In the 0.3 s run a reap happened to fall in the collapse.
- The pauses are no shorter.
- With no pressure the ARC was at the lower end of what 5 s gives alone, in two runs. If
  that's a cost it's a small one, and two runs can't show it.
- The same limits as above: one load, short runs, one Intel Mac.

### With small files

`mac/pressure.sh` with `FILES=300000` uses 300,000 files of 512 bytes to 64K instead
(`mac/files.c`): four threads read, `stat()`, rewrite and remake them, four times in five
in the busy fifth. Three runs each, in turn, every one starting with at least 2,100 MiB
in the ARC (`tools/small.py`). 14 GB of pressure:

| | stock: 15 s, off | 5 s, off | 5 s, on |
|---|---|---|---|
| least left in the private map | 884, 754, 759 MiB | 799, 860, 816 | 436, 548, 521 |
| least held in all | 2,947, 3,006, 3,006 MiB | 2,875, 3,108, 3,060 | 2,586, 2,807, 2,771 |
| swapped out | 15.8, 12.3, 16.0 GB | 17.1, 19.5, 16.5 | 15.0, 15.3, 13.8 |
| operations a second while squeezed | 6,300, 5,859, 4,957 | 5,944, 5,655, 5,122 | 6,444, 5,563, 5,216 |

- **The switch still frees more, but about 300 MiB, and it doesn't show in the swapping or
  the speed.** With large files the two settings together halved the swapping.
- Most of what's left isn't ABD memory. `dnode_t`, `zfs_znode_cache`, `dmu_buf_impl_t` and
  the rest of `kmem_vnode` hold about 1.2 GB for the files the system has open or cached,
  nearly all of it in use, and neither setting frees that.
- **Here older blocks do hold spans.** With both settings on, 45% of the chunks in use just
  after the reap were from before the pressure, against 1 to 2% with large files, and half
  were over 10 s old. 91% were 4K blocks the ARC had written: likely metadata, though the
  trace doesn't say. So grouping chunks by lifetime might help this load. That's one run; the
  one at stock settings agrees (33%, 91%) but caught only 54 spans.
- With no pressure the switch hardly acts: 0.1 to 0.5% of the freed chunks went to the slab,
  much as with it off. No cost was seen, and none could be. Under pressure half of them did,
  against 10 to 15%, with no loss of speed to be seen.
- The Mac got slower from round to round, whatever the setting, so compare the figures in
  the same place in each list. That's why the settings took turns.
- A first round was thrown out: the ARC stays small after pressure, so its runs didn't start
  alike.

## Trying a change

    git clone openzfs-fork ../mine       # or any checkout; edit it there
    make SPL=../mine NAME=mine build-mine/splbench
    ./build-mine/splbench -F 50 -A 6050 -C 300 -j 2 -w 3 -t 110 -G mine.csv copy
    tools/courses.py mine.csv results/sim/copyhalf-*.csv results/vm/half*

That's the command behind the "half" rows. For the default share of RAM, leave
out `-F 50`. For the others:

    ./build/splbench -j 2 -w 15 -t 60 -G f.csv freeze
    ./build/splbench -C 1 -j 1 -w 5 -t 60 freeze        # ZFS nearly idle

`-G` writes four lines a second: ARC size and target, memory held, `spl_free`,
`arc_no_grow`, free pages, file cache, apps, compressor, swap, pages wanted and
level. `-s` sets the seed. Threads still interleave as they like, so repeat runs.
If the build says `arc-extract: no ...() in ...`, a function was renamed: fix
the list in `tools/arc-extract.sh`.

It really allocates what ZFS would hold: about 3 GB for the runs above, and 26%
of whatever you give `-m`. `-m 32` needs a machine with memory to spare. Only
8 GiB has been compared with a real macOS.

## Loads

| Load | What it does |
|---|---|
| `copy` | Files read and written at a steady rate, with transaction groups, while apps hold memory |
| `freeze` | `copy`, while four programs take 2.5 GB each as fast as they can, keep it 2 s, and start again. A heartbeat measures pauses |
| `files` | `mac/load.sh` in miniature: files written, read and deleted. Takes about 85 s |
| `arc`, `txg`, `vnode`, `mixed` | One part of ZFS's allocation each, or all three |
| `swing` | `mixed`, with the ARC flushed to a quarter and refilled every second |
| `pressure`, `squeeze` | `mixed`, with another program taking memory |
| `frag` | Random sizes and lifetimes straight at vmem's bucket heap |

`copy` and `freeze` run ZFS's timers at real speed and use the full model of
memory. The rest are older: timers 15 times faster (`-T`), and a much simpler XNU.
Their published results are in [docs/first-version.md](docs/first-version.md); add
`-O` to repeat them.

`splbench` is macOS 15 and later, with ABD chunks in `IOMallocData`;
`splbench-legacy` is older systems, with them in the bucket heap.

## Reading the output

- `VM` lines (`copy`, `freeze`): the figures in the table above.
- **latency**, **lock hold**: calls into the allocator, timed. They depend on
  guessed XNU costs, so compare versions only.
- **average MiB**: live objects, full magazines in the depot, and buffers free
  inside partly used slabs. This shows where the memory is stuck.
- Every buffer is stamped when it's allocated and checked when it's freed.

## Checks

    make SAN=thread      # build-thread/
    make SAN=address     # build-address/
    make DEBUG=1         # build-debug/, with the allocator's ASSERTs on

ASSERTs and AddressSanitizer pass on short `freeze` and `copy` runs with the
commits, apart from 33 KB the simulator doesn't free at exit. ThreadSanitizer
hasn't been run on this version; it reported 388 races in the first, mostly
statistics, mostly unsorted. Some runs end with 262,140 KiB still counted by
XNU. It's the size of vmem's reserve; the cause isn't known.

The simulator's results are from Linux on an M-series Mac. One `copy` run built on
macOS, with the commits and half of RAM, gave the same: 38% of the time raised, and
an ARC between 821 and 2,232 MiB.

## Files

- `mac/`: real loads and DTrace timings for a Mac with the kext
- `sim/`, `shim/`, `linux/`: the simulated kernel; `load/`: the loads
- `upstream/`: three commits, ready to send
- `patches/`: everything tried, good and bad
- `vm/`: scripts that run a test kext in a macOS VM
- `results/sim`, `results/vm`: the numbers behind the table; `results/mac`: the mini's
- `tools/`: `courses.py` and `figure.py` for `copy`; `stalls.py`, `copies.py` and
  `dumps.py` read VM runs, some of which need spindumps too big to include

Claude (Anthropic's AI) helped with the analysis, the code and the tests.
