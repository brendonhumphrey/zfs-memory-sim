#!/bin/bash
# tools/bundle.sh: packs what others need into share/zfs-memory-sim.tar.gz.
# Leaves out working notes, kexts, and spindumps, which are huge and list
# every process on the machine.
set -e -o pipefail
cd "$(dirname "$0")/.."
t=$(mktemp -d); o=$t/zfs-memory-sim; mkdir -p "$o/docs" "$o/results/vm" share
cp -R .gitignore Makefile README.md load sim shim linux tools patches upstream vm "$o/"
cp docs/FINDINGS.md docs/first-version.md docs/vm-and-simulator.svg "$o/docs/"
cp -R results/sim "$o/results/"
for d in results/vm/*/; do
	n=$(basename "$d"); mkdir "$o/results/vm/$n"
	for f in "$d"*.csv "$d"vm_stat.txt "$d"iostat.txt; do
		[ ! -f "$f" ] || cp "$f" "$o/results/vm/$n/"
	done
done
find "$o" -name .DS_Store -delete
COPYFILE_DISABLE=1 tar czf "$t/b.tgz" -C "$t" zfs-memory-sim
cp "$t/b.tgz" share/.new && mv share/.new share/zfs-memory-sim.tar.gz
ls -l share/zfs-memory-sim.tar.gz
