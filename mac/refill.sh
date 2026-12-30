#!/bin/bash
# Does memory left over from deleted files slow the next writes?
#	sudo mac/refill.sh OUT.csv [PAIRS]
# Writes 6 GiB and deletes it, then times the same write again: at once
# ("held"), or once the SPL holds under 1 GiB ("drained"), alternately.
# Uses only /Volumes/spltest/load.
set -e
[ "$(id -u)" = 0 ] || { echo "run with sudo"; exit 1; }
out=$1; pairs=${2:-3}; dir=/Volumes/spltest/load
[ -n "$out" ] && [ ! -e "$out" ] || { echo "usage: refill.sh NEW.csv [pairs]"; exit 1; }
[ "$(/usr/local/sbin/zpool list -H -o name spltest)" = spltest ] || exit 1
mkdir -p "$dir"
k() { sysctl -n "$1"; }
S=kstat.spl.misc.spl_misc A=kstat.zfs.misc.arcstats
held() { echo $(( $(k $S.os_mem_alloc) >> 20 )); }
now() { perl -MTime::HiRes=time -e 'printf "%.2f", time'; }
fill() {
	local p=()
	for i in 1 2 3; do dd if=/dev/urandom of="$dir/f$i" bs=1m count=2048 2>/dev/null & p+=($!); done
	wait "${p[@]}"; sync
}
empty() { rm -rf "${dir:?}"/*; sync; }
echo "case,waited_s,held_mib,arc_mib,write_s,throttle_timeouts,arc_throttles" | tee "$out"
fill; empty
for n in $(seq "$pairs"); do for c in held drained; do
	w=0
	if [ $c = drained ]; then
		while [ "$(held)" -ge 1024 ] && [ $w -lt 60 ]; do sleep 1; w=$((w + 1)); done
	else sleep 5; w=5; fi	# deletion itself takes a few seconds
	h=$(held); a=$(( $(k $A.size) >> 20 ))
	x=$(k $S.abd_data_throttle_timeouts); y=$(k $A.memory_throttle_count)
	t=$(now); fill; t=$(perl -e "printf '%.1f', $(now) - $t")
	echo "$c,$w,$h,$a,$t,$(( $(k $S.abd_data_throttle_timeouts) - x )),$(( $(k $A.memory_throttle_count) - y ))" | tee -a "$out"
	empty
done; done
