#!/bin/bash
# In the VM: the stall users see.  Copies trees of files onto a raidz with
# rsync, while ./probe stands in for the app in front.  Nothing else takes
# memory, beyond 2 GB held like apps in the background.
#   sudo ./copy.sh
#   sudo ./copy.sh hard   four copies at once, and 5 GB of apps: ZFS keeps itself
#                         to a quarter of RAM, so 2 GB of apps leaves room to spare
# File activity and memory pressure usually come together on ZFS.  Here each
# is had without the other, by capping the ARC as an instrument:
#   quiet1,2  ARC capped, no copying      neither
#   capped1,2 ARC capped, copying         activity without much pressure
#   full1,2   ARC uncapped, copying       both
#   still     ARC left full, no copying   pressure without activity
# Leaves in ~/spl-results/<build>-copy-<time>/: phases.csv, frames.csv (see
# probe.c), sys.csv, iostat.txt, and a spindump at the end of capped1 and full1.
[ "$(id -u)" = 0 ] || { echo "run with sudo"; exit 1; }
[ "$(sysctl -n kern.hv_vmm_present)" = 1 ] || [ "$(sysctl -n hw.model)" = VM0001 ] || { echo "this isn't a VM: stopping"; exit 1; }
here=$(cd "$(dirname "$0")" && pwd)
build=$(cat /usr/local/spltest/loaded) || exit 1
export PATH=/usr/local/sbin:/usr/local/bin:$PATH
pool=splcopy dir=/Volumes/splcopy
[ "$1" = hard ] && { JOBS=${JOBS:-4} APPS_MB=${APPS_MB:-5120}; }
jobs=${JOBS:-2} apps=${APPS_MB:-2048} warm=${WARM:-60} secs=${SECS:-90}
[ -x "$here/probe" ] || { echo "no probe: run this through vm/guest.sh"; exit 1; }

zpool list spltest >/dev/null 2>&1 && { zpool export spltest || { echo "spltest won't export"; exit 1; }; }
if ! zpool list $pool >/dev/null 2>&1 && ! zpool import $pool 2>/dev/null; then
	# Only disks of the odd size that vm/boot.sh gives its own.
	disks=()
	for d in $(ls /dev | grep -E '^disk[0-9]+$'); do
		n=$(diskutil info "$d" 2>/dev/null | sed -n 's/.*Disk Size:.*(\([0-9]*\) Bytes).*/\1/p')
		echo "  $d: ${n:-no size} bytes"
		[ "$n" = 12901679104 ] && disks+=("$d")
	done
	[ ${#disks[@]} = 5 ] || { echo "found ${#disks[@]} of the 5 test disks: restart the VM with vm/boot.sh"
		diskutil list
		ioreg -rc IOBlockStorageDevice -d 1 | grep -E "^\+-o|Vendor|Product"
		ioreg -rc IOPCIDevice -d 1 | grep -E "^\+-o|\"IOName\"|\"vendor-id\"|\"device-id\""
		exit 1; }
	zpool create -f -o ashift=12 $pool raidz "${disks[@]}" || { echo "zpool create failed"; exit 1; }
fi
[ -d $dir ] || { echo "the pool isn't mounted at $dir"; exit 1; }
mdutil -i off $dir >/dev/null 2>&1
rm -rf $dir/copy.*
if [ ! -f $dir/src/done ]; then
	echo "making 5 GB of files to copy: a few minutes, once"
	rm -rf $dir/src; mkdir -p $dir/src/{small,mid,big}
	perl -e 'my ($d) = @ARGV; open R, "/dev/urandom"; binmode R;
	    sub f { my ($p, $n) = @_; open my $o, ">", $p or die "$p: $!"; binmode $o;
		while ($n > 0) { my $k = $n < 1<<20 ? $n : 1<<20; read R, my $b, $k; print $o $b; $n -= $k } close $o }
	    for (1..20000) { my $s = int($_ / 500); mkdir "$d/small/$s"; f("$d/small/$s/$_", 2048 + $_ % 30 * 1024) }
	    f("$d/mid/$_", 1<<20) for 1..2500;
	    f("$d/big/$_", 512<<20) for 1..4' $dir/src || exit 1
	touch $dir/src/done
fi

out=$(eval echo "~${SUDO_USER:-root}")/spl-results/$build-copy$1-$(date +%H%M%S)
mkdir -p "$out"
now() { perl -MTime::HiRes=time -e 'printf "%.2f", time'; }
cmax() { sysctl -n kstat.zfs.misc.arcstats.c_max; }
knob=$(sysctl -aN 2>/dev/null | grep -E '^kstat\.zfs\.darwin\.tunable\.zfs_arc[._]max$' | head -1)
[ -n "$knob" ] || { echo "can't find the ARC size setting"; exit 1; }
full=$(cmax)
arc() {
	sysctl -w "$knob=$1" >/dev/null
	sleep 1
	local c=$(cmax)
	[ $((c / 1048576)) = $(($1 / 1048576)) ] || { echo "the ARC limit is $c, not $1"; exit 1; }
}

run=/tmp/spl-copying pids=()
stop_copies() {
	rm -f $run
	for p in ${cp[@]+"${cp[@]}"}; do pkill -P $p rsync 2>/dev/null; done
	for p in ${cp[@]+"${cp[@]}"}; do wait $p 2>/dev/null; done
	cp=()
}
start_copies() {
	touch $run
	for j in $(seq 1 "$jobs"); do
		( n=0; while [ -f $run ]; do
			n=$(((n + 1) % (jobs > 2 ? 1 : 2))); rm -rf "$dir/copy.$j.$n"
			[ -f $run ] && rsync -a $dir/src/ "$dir/copy.$j.$n/" >/dev/null 2>&1
		done ) & cp+=($!)
	done
}
cp=()
trap 'stop_copies; kill ${pids[@]+"${pids[@]}"} 2>/dev/null; sysctl -w "$knob=$((full - 67108864))" >/dev/null' EXIT

s=kstat.spl.misc.spl_misc
echo "time,arc,held,wanted,level,frees,free_bytes,mallocs,refused,swap_mb" > "$out/sys.csv"
( while :; do
	echo "$(now),$(sysctl -n kstat.zfs.misc.arcstats.size $s.os_mem_alloc $s.spl_vm_pages_wanted kern.memorystatus_vm_pressure_level \
	    $s.spl_osif_free $s.spl_osif_free_bytes $s.spl_osif_malloc_success 2>/dev/null | paste -sd, -),$(sysctl -n $s.spl_xnu_nosleep_refused 2>/dev/null),$(sysctl -n vm.swapusage | sed 's/.*used = \([0-9.]*\)M.*/\1/')"
	sleep 1
done >> "$out/sys.csv" ) & pids+=($!)
vm_stat 1 > "$out/vm_stat.txt" 2>&1 & pids+=($!)
zpool iostat -Hp $pool 1 > "$out/iostat.txt" 2>&1 & pids+=($!)
"$here/probe" "$apps" /usr/local/spltest/probe.dat > "$out/frames.csv" & pids+=($!)

echo "phase,from,to" > "$out/phases.csv"
phase() {	# name, seconds
	local t=$(now)
	echo "$1"
	sleep "$2"
	echo "$1,$t,$(now)" >> "$out/phases.csv"
}
dump() { spindump -notarget 15 20 -file "$out/spindump-$1.txt" >/dev/null 2>&1; }
small=$((512 << 20))
sleep 20
arc $small;	phase quiet1 30
start_copies; sleep "$warm"; phase capped1 "$secs"; dump capped
arc $((full - 67108864)); sleep "$warm"; phase full1 "$secs"; dump full
stop_copies; sleep 15; phase still 45
arc $small; start_copies; sleep "$warm"; phase capped2 "$secs"
arc $((full - 67108864)); sleep "$warm"; phase full2 "$secs"
stop_copies; arc $small; sleep 30; phase quiet2 30
echo "in $out"
