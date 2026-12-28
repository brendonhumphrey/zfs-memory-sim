#!/bin/sh
# Copies the ARC's sizing and reclaim code out of the fork, unchanged, for
# sim/arc_real.c to include: tools/arc-extract.sh FORK OUTPUT
# Stops if something it needs has been renamed or moved.
arc=$1/module/zfs/arc.c os=$1/module/os/macos/zfs/arc_os.c out=$2
fail() { echo "arc-extract: $*" >&2; rm -f "$out"; exit 1; }
fn() {	# FILE FUNCTION: its return type, name and body
	awk -v f="$2" '
	    !p && index($0, f "(") == 1 { print "#line " NR - 1 " \"" FILENAME "\""; print prev; p = 1 }
	    !p && $0 ~ "^[a-z_].*[ *]" f "[(].*[)]$" { print "#line " NR " \"" FILENAME "\""; p = 1 }
	    p { print } p && /^}/ { found = 1; exit } { prev = $0 }
	    END { exit !found }' "$1" || fail "no $2() in $1"
}
{
	echo "/* Copied from the fork by tools/arc-extract.sh: don't edit. */"
	awk '/^typedef enum arc_ovf_level/ { p = 1 } p { print }
	    p && /arc_ovf_level_t;/ { found = 1; exit } END { exit !found }' "$arc" || fail "no arc_ovf_level_t"
	# Needed by the macOS thread, and by each other, in this order.
	for f in arc_all_memory arc_free_memory arc_available_memory; do fn "$os" $f; done
	for f in arc_set_need_free arc_reclaim_needed arc_reduce_target_size \
	    arc_reap_cb_check arc_reap_cb arc_adapt arc_is_overflowing \
	    arc_wait_for_eviction; do fn "$arc" $f; done
	fn "$os" arc_kmem_reap_now
	fn "$os" arc_reclaim_thread
	fn "$os" spl_set_arc_no_grow
} > "$out" || exit 1
[ -s "$out" ] || fail "nothing extracted"
