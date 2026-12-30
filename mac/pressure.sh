#!/bin/bash
# Steady ZFS IO while other programs take memory, about a minute and a half.
#	sudo mac/pressure.sh NEW-OUTDIR MIB ROUNDS HOLD_S [trace]
# Four programs take MIB between them, ROUNDS times over (mac/hog.c).
# MIB 0 takes nothing, to compare with.  NOIO=1: no ZFS IO, for the same reason.
# REAP=1000 sets kmem_reap_interval_ms first, on a kext that has it
# (patches/14-reap-interval.patch), and leaves it so.
# Uses only /Volumes/spltest/load, which it makes and empties itself.
set -e
[ "$(id -u)" = 0 ] || { echo "run with sudo"; exit 1; }
[ -n "$AWAKE" ] || AWAKE=1 exec caffeinate -dimsu -t 3600 "$0" "$@"
here=$(cd "$(dirname "$0")" && pwd)
out=$1 mib=$2 rounds=$3 hold=$4 trace=$5
[ -n "$hold" ] && [ ! -e "$out" ] || { sed -n 3p "$0"; exit 1; }
[ "$(/usr/local/sbin/zpool list -H -o name spltest)" = spltest ] || exit 1
dir=/Volumes/spltest/load
mkdir -p "$out" "$dir"; rm -rf "${dir:?}"/*
now() { perl -MTime::HiRes=time -e 'printf "%.3f\n", time'; }
phase() { echo "$(now),$1" | tee -a "$out/phases.csv"; }
kst() { sysctl kstat.spl.misc.spl_misc kstat.zfs.misc.arcstats kstat.unix.kmem_cache kstat.vmem; vm_stat; echo "kernel_task_cpu: $(top -l 1 -pid 0 -stats time | tail -1)"; }
if [ -n "$REAP" ]; then
	sysctl kstat.spl.misc.spl_misc.kmem_reap_interval_ms="$REAP" | tee "$out/reap.txt"
fi
pids=()
stop() { [ ${#pids[@]} = 0 ] || kill -TERM "${pids[@]}" 2>/dev/null || true; pids=(); }
trap stop EXIT

for i in 1 2 3; do dd if=/dev/urandom of="$dir/big$i" bs=1m count=2048 2>/dev/null & w[i]=$!; done
wait "${w[@]}"; sync
kst > "$out/before.txt"
[ -z "$trace" ] || { "$here/alloc.d" > "$out/alloc.txt" 2> "$out/alloc.err" & pids+=($!); sleep 6; }
phase record
"$here/record" > "$out/record.csv" & pids+=($!)
"$here/hog" beat > "$out/beat.csv" & pids+=($!)
if [ -z "$NOIO" ]; then
	# Each loop ends with its dd: killing the loop alone would leave it.
	for i in 1 2; do
		( trap 'kill $d 2>/dev/null; exit 0' TERM
		while :; do dd if="$dir/big$i" of=/dev/null bs=1m 2>/dev/null & d=$!; wait $d; done ) & pids+=($!)
	done
	( trap 'kill $d 2>/dev/null; exit 0' TERM
	while :; do dd if=/dev/urandom of="$dir/new" bs=1m count=1024 2>/dev/null & d=$!; wait $d; done ) & pids+=($!)
fi
sleep 15
phase take
# Where the memory is while it's wanted: 8 s in and 28 s in.
snap() { sleep "$1"; echo "$(now),$2" >> "$out/snaps.csv"; sysctl kstat.unix.kmem_cache kstat.vmem kstat.spl.misc.spl_misc kstat.zfs.misc.arcstats.size > "$out/$2.txt"; echo "$(now),$2-done" >> "$out/snaps.csv"; }
snap 8 squeezed1 & pids+=($!); snap 28 squeezed2 & pids+=($!)
# And just after a lot of it goes back.
( h() { sysctl -n kstat.spl.misc.spl_misc.os_mem_alloc; }; first=$(h)
while [ "$(h)" -gt $((first * 4 / 5)) ]; do sleep 0.1; done; sleep 0.3; snap 0 returned ) & pids+=($!)
if [ "$mib" -gt 0 ]; then "$here/hog" take "$mib" "$rounds" "$hold" > "$out/hog.csv" || true; else sleep 20; fi
phase after
sleep 35
phase end
kst > "$out/after.txt"
stop; wait || true
rm -rf "${dir:?}"/*; sync
slept=$(tail -2 "$out/record.csv" | head -1 | cut -d, -f3)
[ "$slept" = 0 ] || { echo "the Mac slept for $slept ms: don't use this run" | tee "$out/SLEPT"; exit 1; }
