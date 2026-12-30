#!/bin/bash
# Real file activity on a ZFS test pool, about a minute, recording as it goes.
# IDLE=40 waits that long at the end, not 8 s, to see memory drain.
#	sudo mac/load.sh OUTDIR [trace]
# trace: also time the SPL's calls into XNU with alloc.d.
# Uses only /Volumes/spltest/load, which it makes and empties itself.
set -e
[ "$(id -u)" = 0 ] || { echo "run with sudo"; exit 1; }
# "caffeinate -i" isn't enough: with nobody at it, a Mac in a dark wake still
# goes back to sleep in the middle of a run.  -u makes it a full wake.
[ -n "$AWAKE" ] || AWAKE=1 exec caffeinate -dimsu -t 3600 "$0" "$@"
here=$(cd "$(dirname "$0")" && pwd)
out=$1; trace=$2
[ -n "$out" ] && [ ! -e "$out" ] || { echo "usage: load.sh NEW-OUTDIR [trace]"; exit 1; }
[ "$(/usr/local/sbin/zpool list -H -o name spltest)" = spltest ] || exit 1
dir=/Volumes/spltest/load
mkdir -p "$out" "$dir"
rm -rf "${dir:?}"/*
now() { perl -MTime::HiRes=time -e 'printf "%.3f\n", time'; }
phase() { echo "$(now),$1" | tee -a "$out/phases.csv"; }
kst() { sysctl kstat.spl.misc.spl_misc kstat.zfs.misc.arcstats; sysctl kstat.unix.kmem_cache 2>/dev/null || true; }

# So that every run finds the SSD in the same state.
/usr/local/sbin/zpool trim -w spltest
kst > "$out/before.txt"
[ -z "$trace" ] || { "$here/alloc.d" > "$out/alloc.txt" 2> "$out/alloc.err" & dt=$!; sleep 6; }
phase record; "$here/record" > "$out/record.csv" & rec=$!
stop() { kill "$rec" 2>/dev/null || true; [ -z "$dt" ] || kill -TERM "$dt" 2>/dev/null || true; }
trap stop EXIT
sleep 2
phase write		# 6 GiB, more than the ARC may hold
for i in 1 2 3; do dd if=/dev/urandom of="$dir/big$i" bs=1m count=2048 2>>"$out/dd.txt" & w[i]=$!; done
wait "${w[@]}"; sync
phase read
for i in 1 2 3; do dd if="$dir/big$i" of=/dev/null bs=1m 2>>"$out/dd.txt" & w[i]=$!; done
wait "${w[@]}"
phase small		# 30,000 files of 1 to 32 KiB
perl -e 'my $d=shift; open(R,"</dev/urandom"); sysread(R,my $b,65536); mkdir "$d/s"; for my $i (1..30000){ mkdir "$d/s/".($i%100) if $i<=100; open(F,">","$d/s/".($i%100)."/$i") or die; syswrite(F,$b,1024*(1+$i%32),$i%1000); close F }' "$dir"
sync
find "$dir/s" -type f -print0 | xargs -0 cat > /dev/null
sysctl kstat.unix.kmem_cache kstat.vmem > "$out/loaded.txt"
phase delete
rm -rf "${dir:?}"/*; sync
phase idle
sleep "${IDLE:-8}"
phase end
stop; wait "$rec" 2>/dev/null || true; [ -z "$dt" ] || wait "$dt" || true
trap - EXIT
kst > "$out/after.txt"
slept=$(tail -2 "$out/record.csv" | head -1 | cut -d, -f3)
[ "$slept" = 0 ] || { echo "the Mac slept for $slept ms: don't use this run" | tee "$out/SLEPT"; exit 1; }
