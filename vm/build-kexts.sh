#!/bin/bash
# Builds the unpatched kext and the one with patches 1 to 5, and gathers them
# with their tools in kext/share, ready to copy to the test system.
# Needs Xcode, and: brew install automake libtool gawk coreutils gettext openssl@3
set -e -o pipefail
cd "$(dirname "$0")/.."
root=$PWD; P=/opt/homebrew
# An Intel Homebrew in /usr/local, from an older Mac, has the wrong libraries.
export PATH=$P/bin:$P/sbin:$PATH
missing=
for f in automake libtool gawk coreutils gettext openssl@3; do
	[ -d "$P/opt/$f" ] || missing="$missing $f"
done
if [ -n "$missing" ]; then
	[ -x $P/bin/brew ] || echo "there's no Apple silicon Homebrew in $P: install it from https://brew.sh"
	echo "needed: $P/bin/brew install$missing"; exit 1
fi
[ -d openzfs-fork ] || make openzfs-fork
mkdir -p kext
[ -d kext/stock ] || cp -Rc openzfs-fork kext/stock
if [ ! -d kext/patched ]; then
	cp -Rc openzfs-fork kext/patched.new
	for p in 1-pressure-signal 2-pressure-reap 3-keep-shrinking \
	    4-no-va-qcache 5-nosleep-really; do
		git -C kext/patched.new apply "$root/patches/$p.patch"
	done
	mv kext/patched.new kext/patched
fi
one() {
	cd "$root/kext/$1"
	# Ambrosia needs the kext's pointers as chained fixups.
	grep -q fixup_chains module/os/macos/Makefile.am ||
	    perl -0pi -e 's/(macos_zfs_LDFLAGS = \\\n)/$1\t-Xlinker \\\n\t-fixup_chains \\\n/' module/os/macos/Makefile.am
	# A Makefile from before that flag has to be made again, and the kext relinked.
	grep -q fixup_chains Makefile 2>/dev/null || {
		rm -rf Makefile macos_zfs module/os/macos/zfs.kext
		./autogen.sh
		./configure CPPFLAGS="-I$P/opt/gettext/include -I$P/opt/openssl@3/include" \
		    LDFLAGS="-L$P/opt/gettext/lib -L$P/opt/openssl@3/lib"
	}
	make -j"$(( $(sysctl -n hw.ncpu) / 2 ))"
}
(one stock) >kext/stock.log 2>&1 & a=$!
(one patched) >kext/patched.log 2>&1 & b=$!
wait $a || { tail kext/stock.log; exit 1; }
wait $b || { tail kext/patched.log; exit 1; }

stage=$root/kext/stage; t=$root/kext/tools; s=$root/kext/share
rm -rf "$stage" "$t" "$s"
make -C kext/stock install DESTDIR="$stage" >kext/stage.log 2>&1
for d in usr/local/bin usr/local/sbin usr/local/lib usr/local/libexec \
    usr/local/etc usr/local/share/zfs Library/Filesystems/zfs.fs; do
	mkdir -p "$t/$(dirname "$d")"
	ditto "$stage/$d" "$t/$d"
done
ssl=$(cd $P/opt/openssl@3 && pwd -P)
mkdir -p "$t$ssl/lib" "$t$P/opt" "$s"
cp "$ssl"/lib/lib{ssl,crypto}.3.dylib "$t$ssl/lib/"
ln -sfn "../Cellar/openssl@3/$(basename "$ssl")" "$t$P/opt/openssl@3"
COPYFILE_DISABLE=1 tar --uid 0 --gid 0 --uname root --gname wheel \
    -cf "$s/tools.tar" -C "$t" usr opt Library
for v in stock patched; do
	mkdir -p "$s/$v"
	ditto "kext/$v/module/os/macos/zfs.kext" "$s/$v/zfs.kext"
	codesign -f -s - "$s/$v/zfs.kext"
	codesign -v "$s/$v/zfs.kext"
done
cp vm/guest/*.sh "$s/"
echo "ready: kext/share"
