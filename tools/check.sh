#!/bin/sh
# Builds with ThreadSanitizer, AddressSanitizer and the allocator's ASSERTs,
# and runs a short load under each, side by side.  These look for mistakes,
# not speed, so sharing the CPU is fine.  Output goes to results/check/.
out=results/check
mkdir -p "$out"
make -j8 SAN=thread >"$out/build.txt" 2>&1 &&
make -j8 SAN=address >>"$out/build.txt" 2>&1 &&
make -j8 DEBUG=1 >>"$out/build.txt" 2>&1 || { tail "$out/build.txt"; exit 1; }

run() {
	name=$1; shift
	# Stop a run that hangs, and record how it ended.
	perl -e 'alarm 50; exec @ARGV' "$@" >"$out/$name.txt" 2>&1
	echo "$name: exit $?" >>"$out/summary.txt"
}
rm -f "$out/summary.txt"
TSAN_OPTIONS="halt_on_error=0 history_size=4" \
    run thread build-thread/splbench -j 2 -t 6 -w 2 -L 2000 swing &
run address build-address/splbench -j 2 -t 6 -w 2 -L 2000 swing &
run asserts build-debug/splbench -j 2 -t 6 -w 2 -L 2000 swing &
wait
run asserts-frag build-debug/splbench -j 2 -t 3 -w 1 frag &
run legacy-asserts build-debug/splbench-legacy -j 2 -t 3 -w 1 pressure &
wait
cat "$out/summary.txt"
echo "ThreadSanitizer reports by function:"
grep '^SUMMARY: ThreadSanitizer' "$out/thread.txt" | sed 's/.* in //' |
    sort | uniq -c | sort -rn | head -40
