#!/bin/bash
# Not needed with vm/boot.sh: this is the other way, with SIP off.
# On the Mac: lets spl-stock and spl-patched load kexts, with vz-kext-loader.
# Mounts a patched copy of AVPBooter over Apple's (gone after a restart, so run
# this again then), and patches each VM's own boot files once, keeping backups.
# This Mac needs SIP and Authenticated Root off.
#   vm/patch.sh          vm/patch.sh off    takes the AVPBooter copy away again
# Needs: brew install radare2
set -e -o pipefail
cd "$(dirname "$0")/.."
. vm/where.sh
res=/System/Library/Frameworks/Virtualization.framework/Versions/A/Resources
mounted() { mount | grep -F " on $res " | grep -q union; }
none_running
if [ "$1" = off ]; then
	mounted && sudo umount "$res"
	echo "AVPBooter is Apple's again"; exit 0
fi
for c in "csrutil status" "csrutil authenticated-root status"; do
	$c | head -1 | grep -q disabled || {
		echo "\"$c\" doesn't say disabled on this Mac: vz-kext-loader can't work. Nothing was changed."; exit 1; }
done
PATH=$PATH:/opt/homebrew/bin
command -v r2 >/dev/null || { echo "first: brew install radare2"; exit 1; }
for v in stock patched; do
	[ -d "$SPL_VMS/spl-$v.utm" ] || { echo "no spl-$v: run vm/clones.sh first"; exit 1; }
done
t=$SPL_VMS/vz-kext-loader
pin=a6835d9
if [ ! -d "$t" ]; then
	git clone -q https://github.com/openzfsonosx/vz-kext-loader.git "$t.new"
	git -C "$t.new" checkout -q $pin
	python3 -m venv "$t.new/venv"
	mv "$t.new" "$t"
fi
py=$t/venv/bin/python3
"$py" -c 'import pyimg4, capstone' 2>/dev/null || "$py" -m pip install -q pyimg4 capstone
cd "$t/engine"
if ! mounted; then
	"$py" -m vzkl overlay-build --json > "$t/overlay.json"
	dev=$("$py" -c 'import json,sys; d=json.load(open(sys.argv[1])); sys.exit(d["error"]) if not d["ok"] else print(d["device"])' "$t/overlay.json")
	echo "mounting the patched AVPBooter (asks for your password)"
	sudo mount -t hfs -o union,nobrowse "$dev" "$res"
	mounted || { echo "the mount didn't take"; exit 1; }
fi
for v in stock patched; do
	b=$SPL_VMS/spl-$v.utm
	[ -f "$b/Data/.vzkl-backup/manifest.json" ] && { echo "spl-$v: already patched"; continue; }
	id=$(plutil -extract Information.UUID raw "$b/config.plist")
	echo "patching spl-$v"
	sudo env VZKL_VM_SEARCH_PATHS="$SPL_VMS" "$py" -m vzkl patch-vm "$id"
	[ -f "$b/Data/.vzkl-backup/manifest.json" ] || { echo "spl-$v wasn't patched"; exit 1; }
done
echo "ready: vm/run.sh stock"
