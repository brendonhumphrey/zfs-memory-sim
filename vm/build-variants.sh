#!/bin/bash
# Builds kexts with some of the patches, to see what each one does:
#   vm/build-variants.sh [NAME ...]      all of them by default
#   final  the commits in upstream/, as they'd be sent
#   lowpri final, with ZFS's threads below the app in front (a trial only)
#   half   stock, with ZFS allowed half of RAM, as before October 2026 (a trial)
#   halffinal  half, with the commits in upstream/
#   halflog    halffinal, logging who asks the ARC for memory
#   halfcalm   halflog, asking for 16 times what XNU wants, not 256
#   halftrace  halflog, logging each second's cuts to the ARC and why
#   halfpace   halfcalm and that, with a second between cuts
#   halfwho    halftrace, logging each caller that cuts the ARC
#   halfhold   halfcalm and that, holding still while XNU wants nothing
#   lead   patches 2 and 5        (what they came from)
#   gentle patches 2b and 5       (reaps only what has been idle for a second)
#   five   patch 5 alone          (the freeze)
#   reap   patches 1, 2 and 5     (gives memory back sooner)
#   noqc   patches 4 and 5        (no quantum caches)
# Run vm/build-kexts.sh first.  Each still has to be laid out for Ambrosia
# before vm/boot.sh will take it: vm/boot.sh patched NAME
set -e -o pipefail
cd "$(dirname "$0")/.."
root=$PWD P=/opt/homebrew
export PATH=$P/bin:$P/sbin:$PATH
[ -f kext/stock/Makefile ] || { echo "run vm/build-kexts.sh first"; exit 1; }
one() {
	v=$1; shift
	if [ ! -d "kext/$v" ]; then
		rm -rf "kext/$v.new"
		cp -Rc kext/stock "kext/$v.new"
		for p; do git -C "kext/$v.new" apply "$root/$p.patch"; done
		mv "kext/$v.new" "kext/$v"
	fi
	cd "kext/$v"
	# The copy's Makefile names the folder it came from.
	grep -q "^abs_top_builddir = $PWD\$" Makefile ||
	    ./configure CPPFLAGS="-I$P/opt/gettext/include -I$P/opt/openssl@3/include" \
		LDFLAGS="-L$P/opt/gettext/lib -L$P/opt/openssl@3/lib"
	make -j"$(( $(sysctl -n hw.ncpu) / 2 ))" noinst_zfs.kext
	mkdir -p "$root/kext/share/$v"
	rm -rf "$root/kext/share/$v/zfs.kext"
	ditto module/os/macos/zfs.kext "$root/kext/share/$v/zfs.kext"
	codesign -f -s - "$root/kext/share/$v/zfs.kext"
}
[ $# -gt 0 ] || set -- final half halffinal lowpri gentle lead five reap noqc
for v; do
	case $v in
	gentle)	p="2b-pressure-reap-gentle 5-nosleep-really";;
	lead)	p="2-pressure-reap 5-nosleep-really";;
	half)	p="7-half-of-ram";;
	five)	p="5-nosleep-really";;
	reap)	p="1-pressure-signal 2-pressure-reap 5-nosleep-really";;
	noqc)	p="4-no-va-qcache 5-nosleep-really";;
	final|lowpri|halffinal|halflog|halfcalm|halftrace|halfpace|halfwho|halfhold)	p=;;
	*)	echo "unknown: $v"; exit 1;;
	esac
	set -- $p; p=
	for i; do p="$p patches/$i"; done
	case $v in final|lowpri|half?*) p=$(cd upstream && ls 000*.patch | sed 's/\.patch$//;s/^/upstream\//');; esac
	case $v in half?*) p="$p patches/7-half-of-ram";; esac
	case $v in halflog|halfcalm|halftrace|halfpace|halfwho|halfhold) p="$p patches/8-log-pressure";; esac
	case $v in halfcalm|halfpace|halfhold) p="$p patches/9-pressure-once";; esac
	case $v in halftrace|halfpace|halfwho|halfhold) p="$p patches/11-log-cuts";; esac
	case $v in halfwho|halfhold) p="$p patches/13-log-callers";; esac
	[ $v != halfhold ] || p="$p patches/12-hold-still"
	[ $v != halfpace ] || p="$p patches/10-pace-cuts"
	[ $v != lowpri ] || p="$p patches/6-low-priority"
	names="$names $v"
	echo "building $v"
	(one $v $p) > "kext/$v.log" 2>&1 || { tail -20 "kext/$v.log"; exit 1; }
done
echo "built:$names"
