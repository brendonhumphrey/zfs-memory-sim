#!/bin/bash
# Works in the VM that vm/boot.sh is running, as its admin user:
#   vm/guest.sh USER          installs ZFS's tools there and checks the kext
#   vm/guest.sh USER hang     runs hang.sh, then copies the results back
#   vm/guest.sh USER freeze   a harsher one: tries for the freeze itself
#   vm/guest.sh USER stalls   freeze, apfs and idle in turn, twice: 15 minutes
#   vm/guest.sh USER copy     rsync onto a raidz, with a stand-in for an app
#   vm/guest.sh USER copy hard   more copies, and more memory held by apps
#   vm/guest.sh USER results  only copies them: for after a freeze and a restart
#   vm/guest.sh USER shell    a shell
#   vm/guest.sh USER off      shuts it down
set -e -o pipefail
cd "$(dirname "$0")/.."
. vm/where.sh
u=$1
[ -n "$u" ] || { sed -n '2,12p' vm/guest.sh; exit 1; }
# The VMs share an address, so their host keys go in a file of their own.
o=(-o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR
    -o ControlMaster=auto -o ControlPath=/tmp/spl-ssh-%C -o ControlPersist=60)
# vm/night.sh setup makes this key.
[ ! -f "$SPL_VMS/spl-key" ] || o+=(-i "$SPL_VMS/spl-key")
run() { ssh -t -p 10022 "${o[@]}" "$u@127.0.0.1" "$@"; }
results() {
	mkdir -p results/vm
	scp -q -r -P 10022 "${o[@]}" "$u@127.0.0.1:spl-results/*" results/vm/
	echo "copied to results/vm"
}
case $2 in
"")
	v=$(ps -axo command | sed -n 's/.*loader,file=.*\/\([a-z]*\)\.cpio,.*/\1/p' | head -1)
	[ -n "$v" ] || { echo "no VM with a kext is running: vm/boot.sh"; exit 1; }
	run mkdir -p spl
	scp -q -P 10022 "${o[@]}" kext/share/tools.tar vm/guest/*.sh "$u@127.0.0.1:spl/"
	run sudo "spl/load.sh" "$v" placed;;
hang|freeze)
	run sudo spl/hang.sh "$2" || echo "hang.sh stopped early"
	results;;
copy)
	mkdir -p build
	xcrun clang -O2 -Wall -arch arm64 -mmacosx-version-min=13.0 -o build/probe vm/probe.c
	scp -q -P 10022 "${o[@]}" build/probe vm/guest/copy.sh "$u@127.0.0.1:spl/"
	# Keeps what it says in build/copy.log too.
	run sudo spl/copy.sh "$3" 2>&1 | tee build/copy.log || echo "copy.sh stopped early"
	results;;
stalls)
	scp -q -P 10022 "${o[@]}" vm/guest/hang.sh "$u@127.0.0.1:spl/"
	run sudo sh -c '"for m in freeze apfs idle freeze apfs idle; do spl/hang.sh \$m || exit 1; sleep 15; done"' ||
	    echo "stopped early"
	results;;
results)
	results;;
shell)	run;;
off)	run sudo shutdown -h now;;
*)	echo "unknown: $2"; exit 1;;
esac
