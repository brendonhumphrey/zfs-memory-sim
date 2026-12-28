#!/bin/bash
# Runs a list of kexts through the copy test unattended, one VM boot each.
#   vm/night.sh USER setup            once, with the VM running: see below
#   vm/night.sh USER NAME [NAME ...]  about 20 minutes each, with no VM running
# Kexts must already be in kext/share, laid out for Ambrosia.
# setup asks for the VM's password itself, twice.  It makes an SSH key for this
# VM alone, beside the VMs, and lets USER use sudo in the VM without a password.
# Nothing changes on this Mac beyond that key.  To undo it, in the VM:
#   sudo rm /etc/sudoers.d/spltest; and delete the spl-key files
# Everything it prints is also in build/night.log.
set -e -o pipefail
cd "$(dirname "$0")/.."
. vm/where.sh
u=$1; shift || true
[ -n "$u" ] && [ $# -gt 0 ] || { sed -n '3,4p' vm/night.sh; exit 1; }
key=$SPL_VMS/spl-key
o=(-p 10022 -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR)
if [ "$1" = setup ]; then
	case $u in *[!a-zA-Z0-9._-]*) echo "unexpected user name: $u"; exit 1;; esac
	[ -f "$key" ] || ssh-keygen -q -t ed25519 -N "" -C spl-test-vm -f "$key"
	pub=$(cat "$key.pub")
	ssh -t "${o[@]}" "$u@127.0.0.1" "[ \"\$(sysctl -n hw.model)\" = VM0001 ] || [ \"\$(sysctl -n kern.hv_vmm_present)\" = 1 ] || exit 1
	    mkdir -p ~/.ssh && chmod 700 ~/.ssh
	    grep -qF '$pub' ~/.ssh/authorized_keys 2>/dev/null || echo '$pub' >> ~/.ssh/authorized_keys
	    chmod 600 ~/.ssh/authorized_keys
	    echo '$u ALL=(ALL) NOPASSWD: ALL' > /tmp/spltest.sudo
	    sudo sh -c 'visudo -cqf /tmp/spltest.sudo && install -m 440 -o root -g wheel /tmp/spltest.sudo /etc/sudoers.d/spltest'"
	ssh -i "$key" -o BatchMode=yes "${o[@]}" "$u@127.0.0.1" sudo -n true && echo "ready: shut the VM down, then vm/night.sh $u NAME ..."
	exit
fi
[ -f "$key" ] || { echo "run this first, with the VM running: vm/night.sh $u setup"; exit 1; }
for v; do
	[ -d "kext/share/$v/zfs.kext" ] || { echo "no kext/share/$v"; exit 1; }
done
none_running
mkdir -p build
exec > >(tee build/night.log) 2>&1
caffeinate -ims -w $$ &
vm=
stop() {	# only the VM this script started
	[ -n "$vm" ] && kill -0 "$vm" 2>/dev/null || return 0
	for i in $(seq 1 60); do kill -0 "$vm" 2>/dev/null || return 0; sleep 2; done
	echo "it didn't shut down: cutting its power"
	kill "$vm" 2>/dev/null || true
	sleep 3
}
trap '[ -z "$vm" ] || kill "$vm" 2>/dev/null' EXIT
up() { ssh -i "$key" -o BatchMode=yes -o ConnectTimeout=5 "${o[@]}" "$u@127.0.0.1" sudo -n true 2>/dev/null; }
for v; do
	echo "== $v $(date '+%H:%M:%S')"
	vm/boot.sh patched "$v" < /dev/null & vm=$!
	ok=
	for i in $(seq 1 60); do
		kill -0 "$vm" 2>/dev/null || break
		if up; then ok=1; break; fi
		sleep 5
	done
	if [ -z "$ok" ]; then
		echo "$v: the VM didn't come up"
		kill "$vm" 2>/dev/null || true; sleep 5; vm=
		continue
	fi
	sleep 30	# let it settle
	vm/guest.sh "$u" < /dev/null && vm/guest.sh "$u" copy hard < /dev/null || echo "$v: the test failed"
	vm/guest.sh "$u" off < /dev/null || true
	stop; vm=
	sleep 5
done
echo "all done $(date '+%H:%M:%S')"
