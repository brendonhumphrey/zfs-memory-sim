#!/bin/bash
# Opens a test VM with the kexts shared: vm/run.sh base|stock|patched [recovery]
cd "$(dirname "$0")/.." || exit 1
. vm/where.sh
vm=$SPL_VMS/spl-$1.utm
[ -n "$1" ] && [ -d "$vm" ] || { echo "usage: vm/run.sh base|stock|patched [recovery]   (in $SPL_VMS)"; exit 1; }
none_running
if [ "$2" = recovery ]; then exec ./build/splvm recovery "$vm"; fi
mkdir -p kext/share		# build-kexts.sh fills it
exec ./build/splvm run "$vm" --share "$PWD/kext/share"
