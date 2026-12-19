# Shared helpers for the on-demand Alpine flash VM. Source, don't execute.
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"

ALPINE_VER="3.25.1"
ALPINE_BASE="alpine-${ALPINE_VER}-aarch64-cloudinit-r0.qcow2"
ALPINE_URL="https://dl-cdn.alpinelinux.org/alpine/v3.25/releases/cloud/${ALPINE_BASE}"
ALPINE_SHA512="159a1f9902105e22e678798c7a5ab841c20373db275d5465ad7d9cef5b051673ade25f374c1a1c63ce7d75dd1f9e09b4b58158df9ad6a2a2582daa50ec48c8f1"

QEMU_FW_DIR="$(brew --prefix qemu 2>/dev/null)/share/qemu"
UEFI_CODE="${QEMU_FW_DIR}/edk2-aarch64-code.fd"
UEFI_VARS_SRC="${QEMU_FW_DIR}/edk2-arm-vars.fd"
SSH_PORT="${FLASH_VM_PORT:-2222}"
SSH_KEY="${HERE}/id_ed25519"
SSH_OPTS=(-i "$SSH_KEY" -o IdentitiesOnly=yes -o StrictHostKeyChecking=no
          -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR
          -o PasswordAuthentication=no -o BatchMode=yes -o ConnectTimeout=2)

vm_ssh() { ssh "${SSH_OPTS[@]}" -p "$SSH_PORT" dev@127.0.0.1 "$@"; }
vm_scp() { scp -q "${SSH_OPTS[@]}" -P "$SSH_PORT" "$@"; }

vm_running() {
    [ -f "$HERE/qemu.pid" ] && kill -0 "$(cat "$HERE/qemu.pid")" 2>/dev/null
}
