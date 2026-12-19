#!/usr/bin/env bash
# Convenience wrapper around jl-uboot-tool inside the Alpine flash VM.
# Device: controller in BR23 UBOOT mode (USB 4c4a:2342, BR23 UBOOT1.00).
#
#   flash.sh dump <host-out.bin> [addr] [len]   read flash to host file (default 0 0x100000)
#   flash.sh write <host-in.bin> [addr]        write raw flash image at addr (default 0)
#   flash.sh reset                              reset chip back to app firmware
#   flash.sh tool '<jluboottool args>'          run jluboottool with raw args
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
source "$HERE/common.sh"

cmd=${1:-}
shift || true
JLT="python3 jluboottool.py --chip br23 --device /dev/sg0"
# The Alpine virt kernel has usb-storage built in but sg as a module; load it
# and make /dev/sg* accessible to the dev user before running jl-uboot-tool.
PREP="doas sh -c 'modprobe sg 2>/dev/null || true; chmod 666 /dev/sg* 2>/dev/null || true'; test -e /dev/sg0"

run_in_vm() { "$HERE/vm-run.sh" --usb "$@"; }

case "$cmd" in
    dump)
        out=${1:?usage: flash.sh dump <host-out.bin> [addr] [len]}
        addr=${2:-0}
        len=${3:-0x100000}
        TMP=$(mktemp -d)
        trap 'rm -rf "$TMP"' EXIT
        run_in_vm "$PREP; cd ~/jl-uboot-tool && $JLT 'read $addr $len /tmp/flash-dump.bin'"
        vm_scp dev@127.0.0.1:/tmp/flash-dump.bin "$TMP/flash-dump.bin"
        cp "$TMP/flash-dump.bin" "$out"
        echo "wrote $out ($(wc -c < "$out") bytes)"
        ;;
    write)
        in=${1:?usage: flash.sh write <host-in.bin> [addr]}
        addr=${2:-0}
        [ -f "$in" ] || { echo "no such file: $in" >&2; exit 1; }
        # Start VM once, copy image, run write, keep same session.
        if ! vm_running; then "$HERE/vm-start.sh" --usb; fi
        trap '"$HERE/vm-stop.sh" >/dev/null 2>&1 || true' EXIT
        vm_scp "$in" dev@127.0.0.1:/tmp/flash-write.bin
        vm_ssh "$PREP; cd ~/jl-uboot-tool && $JLT 'write $addr /tmp/flash-write.bin'"
        ;;
    reset)
        run_in_vm "$PREP; cd ~/jl-uboot-tool && $JLT reset" || true
        ;;
    tool)
        args=${1:?usage: flash.sh tool '<args>'}
        run_in_vm "$PREP; cd ~/jl-uboot-tool && $JLT $args"
        ;;
    *)
        sed -n '2,10p' "$0"
        exit 2
        ;;
esac
