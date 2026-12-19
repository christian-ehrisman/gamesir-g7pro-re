#!/usr/bin/env bash
# Convenience wrapper around jl-uboot-tool inside the Alpine flash VM.
# Device: controller in BR23 UBOOT mode (3537? no: USB 4c4a:2342, BR23 UBOOT1.00).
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
JLT="python3 jluboottool.py --chip br23"

ensure_dev() {
    : # Linux VM auto-detects /dev/sg* via jldevfind; modprobe is done in tool invocation
}

run_in_vm() { "$HERE/vm-run.sh" --usb "$@"; }

case "$cmd" in
    dump)
        out=${1:?usage: flash.sh dump <host-out.bin> [addr] [len]}
        addr=${2:-0}
        len=${3:-0x100000}
        TMP=$(mktemp -d)
        trap 'rm -rf "$TMP"' EXIT
        run_in_vm "modprobe sg 2>/dev/null || true; $JLT 'read $addr $len /tmp/flash-dump.bin'"
        vm_scp dev@127.0.0.1:/tmp/flash-dump.bin "$TMP/flash-dump.bin"
        cp "$TMP/flash-dump.bin" "$out"
        echo "wrote $out ($(wc -c < "$out") bytes)"
        ;;
    write)
        in=${1:?usage: flash.sh write <host-in.bin> [addr]}
        addr=${2:-0}
        [ -f "$in" ] || { echo "no such file: $in" >&2; exit 1; }
        TMP=$(mktemp -d)
        trap 'rm -rf "$TMP"' EXIT
        # Start VM once, copy image, run write, keep same session.
        if ! vm_running; then "$HERE/vm-start.sh" --usb; fi
        vm_scp "$in" dev@127.0.0.1:/tmp/flash-write.bin
        vm_ssh "cd ~/jl-uboot-tool && modprobe sg 2>/dev/null || true; $JLT 'write $addr /tmp/flash-write.bin'"
        "$HERE/vm-stop.sh" >/dev/null 2>&1 || true
        ;;
    reset)
        run_in_vm "$JLT reset" || true
        ;;
    tool)
        args=${1:?usage: flash.sh tool '<args>'}
        run_in_vm "$JLT $args"
        ;;
    *)
        sed -n '2,10p' "$0"
        exit 2
        ;;
esac
