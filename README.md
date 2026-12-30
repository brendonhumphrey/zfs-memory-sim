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
