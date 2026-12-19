#!/usr/bin/env bash
# Run a command inside the on-demand Alpine VM, starting and stopping it
# around the command.
#   vm-run.sh [--keep] [--usb|--no-usb] '<shell command in VM>'
# The command runs as user dev in ~/jl-uboot-tool. If --keep is passed the VM
# stays running; otherwise it is powered off afterwards (even on error).
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
source "$HERE/common.sh"

KEEP=0
START_ARGS=()
CMD=""
while [ $# -gt 0 ]; do
    case "$1" in
        --keep) KEEP=1 ;;
        --usb|--no-usb|--first-boot) START_ARGS+=("$1") ;;
        --) shift; CMD="$*"; break ;;
        *) CMD="$*"; break ;;
    esac
    shift
done

if [ ! -f "$HERE/flash-vm.qcow2" ]; then
    "$HERE/build-vm.sh"
fi

started_by_us=0
if ! vm_running; then
    "$HERE/vm-start.sh" "${START_ARGS[@]}"
    started_by_us=1
fi

finish() {
    if [ "$KEEP" = 0 ] && [ "$started_by_us" = 1 ]; then
        "$HERE/vm-stop.sh" >/dev/null 2>&1 || true
    fi
}
trap finish EXIT

if [ -z "$CMD" ]; then
    echo "VM running; attach with:"
    echo "  ssh -i $HERE/id_ed25519 -p $SSH_PORT dev@127.0.0.1"
    exit 0
fi
vm_ssh "cd ~/jl-uboot-tool && $CMD"
