#!/usr/bin/env bash
# Stop the on-demand Alpine flash VM.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
source "$HERE/common.sh"

if ! vm_running; then
    rm -f "$HERE/qemu.pid"
    echo "VM not running"
    exit 0
fi
pid=$(cat "$HERE/qemu.pid")
# Best-effort graceful shutdown, then wait, then kill.
vm_ssh_t 10 "sync; doas poweroff" >/dev/null 2>&1 || true
for _ in $(seq 1 20); do
    kill -0 "$pid" 2>/dev/null || break
    sleep 0.5
done
if ps -p "$pid" >/dev/null 2>&1; then
    kill "$pid" 2>/dev/null || sudo -n kill "$pid" 2>/dev/null || true
    sleep 0.5
fi
if ps -p "$pid" >/dev/null 2>&1; then
    kill -9 "$pid" 2>/dev/null || sudo -n kill -9 "$pid" 2>/dev/null || true
fi
rm -f "$HERE/qemu.pid"
echo "VM stopped"
