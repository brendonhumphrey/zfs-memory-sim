#!/bin/bash
# Boots a VM with its kext already in the kernel: vm/boot.sh stock|patched|base
# or with one from vm/build-variants.sh: vm/boot.sh patched NAME
# SPL_BOOT_ARGS adds kernel boot arguments: SPL_BOOT_ARGS=vmcomp_threads=2 ...
# It also gets five 12 GB disks for a raidz, each limited to SPL_DISK_MBPS (400)
# MB/s: sparse files, in disks/ beside the VMs.  SPL_DISKS=0 leaves them out.
# There's no desktop: reach it with vm/guest.sh, from another Terminal window.
# Ctrl-C here cuts its power.  A debugger can attach on port 1234, even when
# the guest has frozen.  If the kernel panics, QEMU stops.  The guest's console goes to a log beside the VMs.
set -e -o pipefail
cd "$(dirname "$0")/.."
. vm/where.sh
vm=$SPL_VMS/spl-$1.utm v=${2:-$1} t=$SPL_VMS/ambrosia
[ -n "$1" ] && [ -d "$vm" ] || { echo "usage: vm/boot.sh stock|patched|base [NAME]   (in $SPL_VMS)"; exit 1; }
q=$t/qemu/build/qemu-system-aarch64
[ -x "$q" ] && [ -f "$t/ambrosia/target/ambrosia.bin" ] || { echo "run vm/build-qemu.sh first"; exit 1; }
none_running
ecid=$(plutil -extract ECID raw "$vm/Data/machine.bin")
# QEMU takes the auxiliary storage without its first block.
aux=$vm/Data/aux.trimmed
[ -f "$aux" ] || dd if="$vm/Data/AuxiliaryStorage" of="$aux" bs=16384 skip=1 2>/dev/null
bundle=()
if [ "$v" != base ]; then
	k=kext/share/$v/zfs.kext
	[ -d "$k" ] || { echo "no $k: build it first"; exit 1; }
	cat > "$t/config.plist" <<'P'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict><key>Kernel</key><dict><key>Add</key><array>
<dict><key>BundlePath</key><string>Kexts/zfs.kext</string></dict>
</array></dict>
<key>BootArgs</key><string>serial=3 -v @ARGS@</string></dict></plist>
P
	sed -i '' "s/ @ARGS@/${SPL_BOOT_ARGS:+ $SPL_BOOT_ARGS}/" "$t/config.plist"
	"$t/ambrosia/target/release/ambrosia-bundle" create --config "$t/config.plist" \
	    --kext "$k" --output "$t/$v.cpio"
	bundle=(-device "loader,file=$t/$v.cpio,addr=0x120000000,force-raw=on")
fi
disks=()
n=${SPL_DISKS:-5}
if [ "$n" -gt 0 ]; then
	grep -q pci_link_capabilities_ascending "$t/qemu/hw/virtio/virtio-blk-pci.c" ||
	    { echo "run vm/build-qemu.sh again: macOS would hang on the extra disks"; exit 1; }
	mkdir -p "$SPL_VMS/disks"
	for i in $(seq 1 "$n"); do
		d=$SPL_VMS/disks/d$i.img
		[ -f "$d" ] || mkfile -n 12304m "$d"
		disks+=(-drive "file=$d,if=none,id=d$i,format=raw,throttling.bps-total=$((${SPL_DISK_MBPS:-400} * 1000000))"
		    -device "${SPL_DISK_DEV:-virtio-blk-pci,num-queues=1},drive=d$i")
	done
fi
mkdir -p "$SPL_VMS/logs"
log=$SPL_VMS/logs/$v-$(date +%m%d-%H%M%S).log
echo "$v is starting, with $n extra disks.  Console: $log"
echo "In a minute, from another window: vm/guest.sh USER"
exec "$q" -accel hvf,kernel-irqchip=on -M "vmapple,uuid=$ecid" -m 8G -smp 4 \
    -bios "$t/ambrosia/target/ambrosia.bin" \
    -drive "file=$aux,if=pflash,format=raw" \
    -drive "file=$vm/Data/disk.img,if=pflash,format=raw" \
    -drive "file=$aux,if=none,id=aux,format=raw" \
    -drive "file=$vm/Data/disk.img,if=none,id=root,format=raw" \
    -device vmapple-virtio-blk-pci,variant=aux,drive=aux \
    -device vmapple-virtio-blk-pci,variant=root,drive=root \
    ${disks[@]+"${disks[@]}"} \
    -netdev user,id=net0,ipv6=off,hostfwd=tcp:127.0.0.1:10022-:22 \
    -device virtio-net-pci,netdev=net0,romfile= \
    -no-reboot -display none -monitor none -serial "file:$log" -gdb tcp:127.0.0.1:1234 \
    ${bundle[@]+"${bundle[@]}"}
