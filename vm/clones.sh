#!/bin/bash
# Copies spl-base, once it is set up, to spl-stock and spl-patched: one VM
# for each kext.  Leaves any that already exist alone.
set -e
cd "$(dirname "$0")/.."
. vm/where.sh
none_running
base=$SPL_VMS/spl-base.utm
[ -d "$base" ] || { echo "no $base: run vm/setup.sh first"; exit 1; }
[ -f "$base/config.plist" ] || vm/config.sh "$base" spl-base
for v in stock patched; do
	d=$SPL_VMS/spl-$v.utm
	[ -d "$d" ] && { echo "spl-$v: already there"; continue; }
	rm -rf "$d.new"
	cp -Rc "$base" "$d.new"
	vm/config.sh "$d.new" "spl-$v"
	mv "$d.new" "$d"
	echo "spl-$v: ready"
done
echo "next: vm/build-qemu.sh and vm/build-kexts.sh, then vm/boot.sh stock"
