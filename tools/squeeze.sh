#!/bin/sh
# One squeeze run: tools/squeeze.sh VARIANT SEED [splbench options]
v=$1 s=$2; shift 2
out=${OUT:-results/squeeze}
o="$out/$v-$s$(echo "$*" | tr -d ' ').txt"
mkdir -p "$out"
perl -e 'alarm 50; exec @ARGV' ./build-$v/splbench -T 1 -j 1 -w 3 -t ${SECS:-9} -M 90 \
    -s "$s" -l "$v$(echo "$*" | tr -d " ")" "$@" squeeze >"$o" 2>&1
r=$?
grep -E 'SQUEEZE|PANIC|CORRUPT' "$o"
[ $r = 0 ] || echo "$v seed $s: exit $r"
