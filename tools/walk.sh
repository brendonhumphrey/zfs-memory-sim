#!/bin/sh
# Compares free-list walk limits.  Runs go one at a time, because they'd
# disturb each other's timings, and seeds are interleaved so that drift in the
# host's speed doesn't favour one limit.  Usage: tools/walk.sh OUT.csv
out=${1:-results/walk.csv}
mkdir -p "$(dirname "$out")"
rm -f "$out"
for seed in 1 2 3; do
	for w in 0 10 100 1000; do
		./build/splbench -W $w -s $seed -j 2 -t 3 -w 1 -c "$out" \
		    frag >/dev/null || exit 1
	done
	for w in 0 1000; do
		./build/splbench -W $w -s $seed -j 1 -t 4 -w 2 -M 90 \
		    -c "$out" swing >/dev/null || exit 1
	done
done
