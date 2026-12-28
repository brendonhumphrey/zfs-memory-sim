#!/bin/bash
# In the VM: fills the ARC, applies memory pressure, and records how much
# memory ZFS gives back.
#   sudo ./pressure.sh level     the level alone, without wanting memory
#   sudo ./pressure.sh real      real memory demand
# Writes ~/spl-results/<build>-<mode>-<time>.csv
set -e
[ "$(id -u)" = 0 ] || { echo "run with sudo"; exit 1; }
[ "$(sysctl -n kern.hv_vmm_present)" = 1 ] || [ "$(sysctl -n hw.model)" = VM0001 ] || { echo "this isn't a VM: stopping"; exit 1; }
mode=$1
case $mode in level|real) ;; *) echo "usage: pressure.sh level|real"; exit 1;; esac
build=$(cat /usr/local/spltest/loaded)
export PATH=/usr/local/sbin:/usr/local/bin:$PATH
command -v zpool >/dev/null || { echo "load a kext first: load.sh"; exit 1; }
out=$(eval echo "~${SUDO_USER:-root}")/spl-results
mkdir -p "$out"
csv=$out/$build-$mode-$(date +%H%M%S).csv
img=/usr/local/spltest/pool.img

k() { sysctl -n "$1" 2>/dev/null || echo ""; }
sample() {
	local a=kstat.spl.misc.spl_misc
	echo "$(($(date +%s) - t0)),$1,$(k kstat.zfs.misc.arcstats.size),$(k kstat.zfs.misc.arcstats.c),$(k $a.os_mem_alloc),$(k $a.spl_osif_malloc_bytes),$(k $a.spl_osif_free_bytes),$(k $a.spl_spl_free),$(k $a.spl_vm_pages_wanted),$(k $a.spl_vm_pressure_level),$(k kern.memorystatus_vm_pressure_level)" >> "$csv"
}

if ! zpool list spltest >/dev/null 2>&1; then
	mkfile -n 12g "$img"
	zpool create -f -O compression=off -O atime=off spltest "$img"
fi
dir=/Volumes/spltest
[ -d "$dir" ] || { echo "the pool isn't mounted at $dir"; exit 1; }

echo "filling the ARC"
if [ ! -d "$dir/small" ]; then
	mkdir "$dir/small"
	dd if=/dev/urandom of="$dir/big" bs=1m count=4096 2>/dev/null
	for i in $(seq 1 20000); do head -c 16384 /dev/urandom > "$dir/small/$i"; done
fi
cat "$dir/big" > /dev/null
find "$dir/small" -type f -exec cat {} + > /dev/null

echo "t,phase,arc_size,arc_c,os_mem_alloc,osif_malloc,osif_free,spl_free,pages_wanted,spl_level,xnu_level" > "$csv"
t0=$(date +%s)
for i in 1 2 3 4 5; do sample before; sleep 1; done
if [ $mode = level ]; then
	memory_pressure -S -l warn -s 30 >/dev/null 2>&1 &
else
	memory_pressure -l warn >/dev/null 2>&1 &
fi
mp=$!
trap 'kill $mp 2>/dev/null || true' EXIT
for i in $(seq 1 30); do sample pressure; sleep 1; done
kill $mp 2>/dev/null || true
for i in $(seq 1 15); do sample after; sleep 1; done
echo "wrote $csv"
