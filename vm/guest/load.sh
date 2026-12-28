#!/bin/bash
# In the VM: installs one build of the kext and its tools.
#   sudo ./load.sh stock|patched [placed]
# placed: vm/boot.sh has already put the kext in the kernel, so only the tools
# need installing.  Otherwise:
# The first time, macOS blocks it: allow it in System Settings > Privacy &
# Security, restart, and run this again.  Changing builds needs that too.
set -e
[ "$(id -u)" = 0 ] || { echo "run with sudo"; exit 1; }
[ "$(sysctl -n kern.hv_vmm_present)" = 1 ] || [ "$(sysctl -n hw.model)" = VM0001 ] || { echo "this isn't a VM: stopping"; exit 1; }
here=$(cd "$(dirname "$0")" && pwd)
v=$1
loaded() { kmutil showloaded 2>/dev/null | grep -q org.openzfsonosx.zfs; }
if [ "$2" = placed ]; then
	loaded || { echo "the kext isn't in the kernel: look for \"AuxKC\" in the console log"; exit 1; }
elif [ ! -d "$here/$v/zfs.kext" ]; then
	echo "usage: load.sh stock|patched [placed]"; exit 1
elif loaded; then
	echo "a ZFS kext is already loaded: restart the VM first"; exit 1
fi
# Copies each folder of ours into place, never / or /Library as a whole, which
# would change their ownership.  The tools come as an archive because the
# shared folder can't pass on symbolic links.
install_tools() {
	local root=$1 tmp d
	tmp=$(mktemp -d /private/tmp/zfs-tools.XXXXXX)
	tar -xf "$here/tools.tar" -C "$tmp"
	for d in usr/local/bin usr/local/sbin usr/local/lib usr/local/libexec \
	    usr/local/etc usr/local/share/zfs Library/Filesystems/zfs.fs \
	    opt/homebrew/Cellar opt/homebrew/opt; do
		mkdir -p "$root/$(dirname "$d")"
		ditto "$tmp/$d" "$root/$d"
	done
	rm -rf "$tmp"
}
if [ ! -f /usr/local/spltest/tools-ok ]; then
	install_tools ""
	mkdir -p /usr/local/spltest
	touch /usr/local/spltest/tools-ok
fi
mkdir -p /usr/local/spltest
if [ "$2" = placed ]; then
	echo "$v" > /usr/local/spltest/loaded
	kmutil showloaded --bundle-identifier org.openzfsonosx.zfs 2>/dev/null | tail -1
	/usr/local/bin/zpool version || /usr/local/sbin/zpool version
	echo "ready: $v"; exit 0
fi
dst=/Library/Extensions/zfs.kext
if ! diff -rq "$here/$v/zfs.kext" "$dst" >/dev/null 2>&1; then
	[ -d "$dst" ] && mv "$dst" "$(mktemp -d /private/tmp/zfs-old.XXXXXX)/"
	ditto "$here/$v/zfs.kext" "$dst"
	chown -R root:wheel "$dst"
	chmod -R go-w "$dst"
fi
mkdir -p /usr/local/spltest
kmutil load -p "$dst"
echo "$v" > /usr/local/spltest/loaded
echo "loaded: $v"
