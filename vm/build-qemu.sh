#!/bin/bash
# Builds what runs the VMs with a kext in them: QEMU, in steelbrain's version,
# and Ambrosia, boot firmware that puts kexts in the guest's kernel itself.
# Neither this Mac nor the guest needs SIP off for it.
# Needs Xcode's command line tools and the native Homebrew packages below.
set -e -o pipefail
cd "$(dirname "$0")/.."
. vm/where.sh
P=/opt/homebrew
export PATH=$P/opt/rustup/bin:$P/bin:$PATH
missing=
for f in ninja pkgconf glib pixman gnutls libslirp python@3.13 rustup; do
	[ -d "$P/opt/$f" ] || missing="$missing $f"
done
if [ -n "$missing" ]; then
	[ -x $P/bin/brew ] || echo "there's no Apple silicon Homebrew in $P: install it from https://brew.sh"
	echo "needed: $P/bin/brew install$missing"; exit 1
fi
t=$SPL_VMS/ambrosia
mkdir -p "$t"
fetch() {	# DIR URL COMMIT
	[ -d "$t/$1" ] && return
	rm -rf "$t/$1.new"
	git init -q "$t/$1.new"
	git -C "$t/$1.new" fetch -q --depth 1 "$2" "$3"
	git -C "$t/$1.new" checkout -q FETCH_HEAD
	mv "$t/$1.new" "$t/$1"
}
echo "fetching the sources"
fetch qemu https://github.com/steelbrain/qemu-reims-vgpu.git f76b5560a323450d10542bce90a946b2124b59fe
fetch ambrosia https://github.com/steelbrain/ambrosia.git 4e0a8cf13a588ccef7725d86ec68eb29963ecb97
# Without this it takes a debugging symbol for the kext's kmod_info.
grep -q N_STAB:\ u32 "$t/ambrosia/crates/ambrosia/src/kext.rs" ||
    git -C "$t/ambrosia" apply "$PWD/vm/ambrosia-stabs.patch"
# Without this macOS 27 finds extra disks but never starts them.
grep -q pci_link_capabilities_ascending "$t/qemu/hw/virtio/virtio-blk-pci.c" ||
    git -C "$t/qemu" apply "$PWD/vm/qemu-disks.patch"
echo "building Ambrosia"
(cd "$t/ambrosia" && make && cargo build --release -p ambrosia-bundle) > "$t/ambrosia.log" 2>&1 ||
    { tail -20 "$t/ambrosia.log"; exit 1; }
echo "building QEMU: several minutes the first time"
mkdir -p "$t/qemu/build"
(cd "$t/qemu/build" && { [ -f build.ninja ] || ../configure --python=$P/opt/python@3.13/bin/python3.13 \
    --target-list=aarch64-softmmu --enable-hvf --enable-slirp --enable-gnutls \
    --enable-pixman --enable-fdt=internal --disable-reims-vgpu --disable-docs --disable-sdl \
    --disable-gtk --disable-spice --disable-werror; } && ninja qemu-system-aarch64) > "$t/qemu.log" 2>&1 ||
    { tail -20 "$t/qemu.log"; exit 1; }
"$t/qemu/build/qemu-system-aarch64" -M help | grep vmapple
echo "ready: vm/boot.sh stock"
