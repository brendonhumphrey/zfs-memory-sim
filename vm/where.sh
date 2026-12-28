# Sourced by the other scripts: where the VMs live.  SPL_VMS overrides it.
if [ -z "$SPL_VMS" ]; then
	SPL_VMS=$HOME/VMs
	[ -d /Volumes/nvmeext/brendon ] && SPL_VMS=/Volumes/nvmeext/brendon/VMs
fi
# One at a time: the clones share a machine identity, and would skew timings.
none_running() {
	local pids
	pids=$(pgrep -f '^[^ ]*(splvm (run|recovery|install) |qemu-system-aarch64 .*vmapple)') || return 0
	echo "a VM is already running: shut it down first"
	ps -o pid=,etime=,command= -p "$(echo $pids | tr ' ' ',')" | cut -c1-150
	exit 1
}
