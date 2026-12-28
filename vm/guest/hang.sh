#!/bin/bash
# In the VM: tries to bring on the freeze, and records it.
#   sudo ./hang.sh          takes memory up to XNU's critical level and holds it
#   sudo ./hang.sh freeze   takes all of it at once, again and again
# Two controls for freeze, with the pool exported, so ZFS holds next to nothing:
#   sudo ./hang.sh apfs     the same files, read and written on APFS
#   sudo ./hang.sh idle     no files read or written, only the memory taken
# Fills the ARC, keeps reading and writing, then takes memory up to XNU's
# critical level for a minute.  Leaves in ~/spl-results/<build>-<mode>-<time>/:
#   beat.csv     a line every half second; a gap is the whole system stalling
#   tick.csv     every 0.1 s from one small process that starts nothing new
#   vm_stat.txt  macOS's page counts, each second
#   io.csv       how long each small write and sync to the pool took
#   spindump.txt what every thread was waiting for, sampled throughout
# If the VM freezes for good, wait five minutes, then power it off: what was
# written before the freeze is still there.
[ "$(id -u)" = 0 ] || { echo "run with sudo"; exit 1; }
[ "$(sysctl -n kern.hv_vmm_present)" = 1 ] || [ "$(sysctl -n hw.model)" = VM0001 ] || { echo "this isn't a VM: stopping"; exit 1; }
build=$(cat /usr/local/spltest/loaded) || exit 1
mode=${1:-hang}
case $mode in hang|freeze|apfs|idle) ;; *) echo "usage: hang.sh [freeze|apfs|idle]"; exit 1;; esac
export PATH=/usr/local/sbin:/usr/local/bin:$PATH
dir=/Volumes/spltest
if [ $mode = apfs ] || [ $mode = idle ]; then
	if zpool list spltest >/dev/null 2>&1; then
		# The last run's readers may still be finishing.
		for i in $(seq 1 30); do
			zpool export spltest 2>/dev/null && break
			sleep 2
		done
		! zpool list spltest >/dev/null 2>&1 || { echo "the pool won't export"; exit 1; }
	fi
	dir=/usr/local/spltest/apfs
	free=$(df -g /usr/local/spltest | awk 'NR==2 {print $4}')
	[ -d "$dir/small" ] || [ "$free" -ge 16 ] || { echo "only $free GB free: this needs 16"; exit 1; }
	mkdir -p "$dir"
elif ! zpool list spltest >/dev/null 2>&1; then
	img=/usr/local/spltest/pool.img
	if [ -f "$img" ]; then
		zpool import -d /usr/local/spltest spltest || exit 1
	else
		mkfile -n 12g "$img" &&
		zpool create -f -O compression=off -O atime=off spltest "$img" || exit 1
	fi
fi
[ -d "$dir" ] || { echo "the pool isn't mounted at $dir"; exit 1; }
out=$(eval echo "~${SUDO_USER:-root}")/spl-results/$build-$mode-$(date +%H%M%S)
mkdir -p "$out"
a=kstat.spl.misc.spl_misc
k() { sysctl -n "$1" 2>/dev/null; }
now() { perl -MTime::HiRes=time -e 'printf "%.2f", time'; }

echo "$mode: filling the cache"
if [ $mode != idle ] && [ ! -d "$dir/small" ]; then
	mkdir "$dir/small"
	dd if=/dev/urandom of="$dir/big" bs=1m count=4096 2>/dev/null
	for i in $(seq 1 20000); do head -c 16384 /dev/urandom > "$dir/small/$i"; done
fi
if [ $mode != idle ]; then
	cat "$dir/big" > /dev/null
	find "$dir/small" -type f -exec cat {} + > /dev/null
fi

pids=()
trap 'kill "${pids[@]}" 2>/dev/null' EXIT
echo "time,arc_size,os_mem_alloc,pages_wanted,xnu_level,refused" > "$out/beat.csv"
( while :; do
	echo "$(now),$(k kstat.zfs.misc.arcstats.size),$(k $a.os_mem_alloc),$(k $a.spl_vm_pages_wanted),$(k kern.memorystatus_vm_pressure_level),$(k $a.spl_xnu_nosleep_refused)"
	sleep 0.5
done >> "$out/beat.csv" ) & pids+=($!)
perl -MTime::HiRes=time,sleep -e '$| = 1; print "time\n";
    for (;;) { printf "%.2f\n", time; sleep 0.1 }' > "$out/tick.csv" & pids+=($!)
vm_stat 1 > "$out/vm_stat.txt" 2>&1 & pids+=($!)
sysctl vm.swapusage > "$out/swap-before"
echo "time,seconds" > "$out/io.csv"
( while :; do
	t=$(now); dd if=/dev/zero of="$dir/probe" bs=16k count=4 2>/dev/null; sync
	echo "$t,$(perl -e 'printf "%.2f", $ARGV[1]-$ARGV[0]' "$t" "$(now)")"
	sleep 0.5
done >> "$out/io.csv" ) & pids+=($!)
if [ $mode != idle ]; then
( while :; do cat "$dir/big" > /dev/null; done ) & pids+=($!)
( while :; do find "$dir/small" -type f -exec cat {} + > /dev/null; done ) & pids+=($!)
( while :; do dd if=/dev/zero of="$dir/churn" bs=128k count=8192 2>/dev/null; done ) & pids+=($!)
fi
spindump -notarget 75 100 -file "$out/spindump.txt" >/dev/null 2>&1 & sd=$!
sleep 10
echo "taking memory for a minute"
date +%s > "$out/pressure-start"; sync
if [ $mode = hang ]; then
	memory_pressure -l critical > "$out/memory_pressure.txt" 2>&1 & mp=$!
else
	# Four programs that each grab 2.5 GB of random data, which can't be
	# compressed, as fast as they can, keep it two seconds, and start again.
	( trap 'kill $(jobs -p) 2>/dev/null; exit' TERM
	while :; do
		for i in 1 2 3 4; do
			perl -e 'open R, "/dev/urandom"; sysread R, $r, 32<<20;
			    for (1..80) { my $c = $r; substr($c, 0, 1) = chr($_); push @a, $c } sleep 2' &
		done
		wait
		echo "$(now) round done"
	done > "$out/rounds.txt" 2>&1 ) & mp=$!
fi
pids+=($mp)
sleep 60
kill $mp 2>/dev/null
date +%s > "$out/pressure-end"
sysctl vm.swapusage > "$out/swap-after"
sleep 10
kill "${pids[@]}" 2>/dev/null
echo "waiting for spindump to write its report"
wait $sd
echo "longest gap between beats: $(awk -F, 'NR>2 && $1-p>m {m=$1-p} NR>1 {p=$1} END {printf "%.1f s", m}' "$out/beat.csv")"
echo "slowest small write:       $(awk -F, 'NR>1 && $2>m {m=$2} END {printf "%.1f s", m}' "$out/io.csv")"
echo "ZFS threads in the report: $(grep -c openzfsonosx.zfs "$out/spindump.txt" 2>/dev/null) lines"
echo "in $out"
