#!/bin/sh
# Rebuilds the versions of the allocator that were tested, in variants/, from
# the pinned commit: tools/variants.sh [NAME ...]   (all of them by default)
# Then: make SPL=variants/NAME NAME=NAME build-NAME/splbench
cd "$(dirname "$0")/.." || exit 1
[ -d openzfs-fork ] || make openzfs-fork || exit 1
[ $# -gt 0 ] || set -- $(ls patches/variants | sed 's/\.patch$//')
mkdir -p variants
for v; do
	[ -d "variants/$v" ] && { echo "$v: already there"; continue; }
	cp -Rc openzfs-fork "variants/$v" &&
	git -C "variants/$v" apply "$PWD/patches/variants/$v.patch" &&
	echo "$v: ready" || exit 1
done
