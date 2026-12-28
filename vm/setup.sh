#!/bin/bash
# Makes the first test VM, spl-base, on the Mac itself: builds splvm, downloads
# the newest macOS this Mac can run in a VM (from Apple), installs it and opens
# it.  Safe to run again: it carries on where it stopped.  Then see clones.sh.
#   vm/setup.sh [diskGB]
set -e -o pipefail
cd "$(dirname "$0")/.."
. vm/where.sh
disk=${1:-80}
vm=$SPL_VMS/spl-base.utm
new=$SPL_VMS/spl-installing.utm
[ "$(uname -sm)" = "Darwin arm64" ] || { echo "this needs an Apple silicon Mac"; exit 1; }
xcrun --find swiftc >/dev/null 2>&1 || { echo "install Xcode or its command line tools first: xcode-select --install"; exit 1; }
none_running
caffeinate -i -w $$ &

mkdir -p "$SPL_VMS"
echo "VMs go in $SPL_VMS"
vm/build.sh
if [ ! -d "$vm" ]; then
	free=$(df -g "$SPL_VMS" | awk 'NR==2 {print $4}')
	[ "$free" -ge 80 ] || { echo "only $free GB free; this needs about 80"; exit 1; }
	url=$(./build/splvm latest)
	case $url in https://updates.cdn-apple.com/*.ipsw|https://*.apple.com/*.ipsw) ;; *) echo "unexpected address: $url"; exit 1;; esac
	name=$(basename "$url")
	ipsw=$SPL_VMS/$name
	# Use what an earlier version of this script downloaded.
	for f in "$name" "$name.part"; do
		if [ -f "$HOME/VMs/$f" ] && [ ! -e "$SPL_VMS/$f" ]; then
			echo "moving $f from ~/VMs"
			mv "$HOME/VMs/$f" "$SPL_VMS/$f"
		fi
	done
	if [ ! -f "$ipsw" ]; then
		echo "downloading $url"
		curl -fL --retry 5 -C - -o "$ipsw.part" "$url"
		mv "$ipsw.part" "$ipsw"
	fi
	rm -rf "$new"		# only ever a failed attempt of this script
	./build/splvm install "$new" "$ipsw" "$disk"
	mv "$new" "$vm"
fi
cat <<EOF

Opening spl-base.  In its window, go through macOS's setup and make an admin
user, leaving FileVault off.  Turn on Remote Login (System Settings > General >
Sharing), then shut it down.  SIP stays on.  Next: vm/clones.sh
EOF
exec vm/run.sh base
