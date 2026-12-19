#!/usr/bin/env bash
# Start the Alpine flash VM on demand, headless, with SSH on 127.0.0.1:2222.
# Pass --usb to force USB passthrough (4c4a:2342) or --first-boot for build.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
source "$HERE/common.sh"

FIRST_BOOT=0
FORCE_USB=""
for a in "$@"; do
    case "$a" in
        --first-boot) FIRST_BOOT=1 ;;
        --usb) FORCE_USB=1 ;;
        --no-usb) FORCE_USB=0 ;;
        *) echo "unknown option $a" >&2; exit 2 ;;
    esac
done

if [ ! -f "$HERE/flash-vm.qcow2" ] || [ ! -f "$HERE/seed.iso" ]; then
    echo "VM not built; run $HERE/build-vm.sh first" >&2
    exit 1
fi
if vm_running; then
    echo "VM already running (pid $(cat "$HERE/qemu.pid"))"
    exit 0
fi

# Attach the controller in BR23 UBOOT mode if present on this Mac.
if [ -z "$FORCE_USB" ]; then
    if system_profiler SPUSBDataType 2>/dev/null | grep -qiE '0x4c4a|4c4a'; then
        FORCE_USB=1
    else
        FORCE_USB=0
    fi
fi

# Reset UEFI vars each boot: a failed USB boot attempt can rewrite BootOrder
# in the persistent vars file and leave the VM dropping to the EFI shell.
cp -f "$UEFI_VARS_SRC" "$HERE/vars.fd"

ARGS=(
    -M virt -cpu host -accel hvf -smp 1 -m 512
    -drive "if=pflash,format=raw,readonly=on,file=$UEFI_CODE"
    -drive "if=pflash,format=raw,file=$HERE/vars.fd"
    -drive "file=$HERE/flash-vm.qcow2,if=virtio,format=qcow2"
    -drive "file=$HERE/seed.iso,media=cdrom,format=raw,readonly=on"
    -device virtio-net-pci,netdev=n0
    -netdev "user,id=n0,hostfwd=tcp:127.0.0.1:${SSH_PORT}-:22"
    -display none -serial "file:$HERE/serial.log" -monitor none
)
if [ "$FORCE_USB" = 1 ]; then
    ARGS+=(-device qemu-xhci -device usb-host,vendorid=0x4c4a,productid=0x2342)
fi

sudo -n rm -f "$HERE/qemu.pid" 2>/dev/null || true
rm -f "$HERE/qemu.pid" "$HERE/serial.log"
if [ "$FORCE_USB" = 1 ]; then
    # QEMU's libusb backend needs root on macOS to detach Apple's
    # IOUSBMassStorageDriver from the BR23 UBOOT device. The host has
    # passwordless sudo configured for this workflow. Do NOT use -daemonize
    # on macOS: QEMU's fork() after Swift/ObjC init crashes on this host.
    if ! sudo -n true 2>/dev/null; then
        echo "USB passthrough needs passwordless sudo for qemu (libusb detach)" >&2
        exit 1
    fi
    sudo -n sh -c 'echo $$ > "$1"; chmod 644 "$1"; shift; exec "$@"' \
        _ "$HERE/qemu.pid" qemu-system-aarch64 "${ARGS[@]}" >"$HERE/qemu.log" 2>&1 &
    for _ in $(seq 1 20); do [ -s "$HERE/qemu.pid" ] && break; sleep 0.1; done
else
    nohup qemu-system-aarch64 "${ARGS[@]}" >"$HERE/qemu.log" 2>&1 &
    echo $! > "$HERE/qemu.pid"
fi

# Wait for the serial console boot marker before opening any hostfwd
# connection; connecting too early wedges the slirp forward for a long time.
echo -n "waiting for VM boot"
booted=0
for _ in $(seq 1 120); do
    if grep -q "login:" "$HERE/serial.log" 2>/dev/null; then booted=1; break; fi
    echo -n "."
    sleep 0.5
done
echo
if [ "$booted" != 1 ]; then
    echo "VM did not boot; see $HERE/serial.log / $HERE/qemu.log" >&2
    tail -30 "$HERE/serial.log" 2>/dev/null || true
    exit 1
fi
sleep 2

echo -n "waiting for VM ssh"
ok=0
for _ in $(seq 1 60); do
    if vm_ssh_t 5 true >/dev/null 2>&1; then ok=1; break; fi
    echo -n "."
    sleep 1
done
echo
if [ "$ok" != 1 ]; then
    echo "VM did not come up; see $HERE/serial.log / $HERE/qemu.log" >&2
    tail -30 "$HERE/serial.log" 2>/dev/null || true
    exit 1
fi
echo "VM started (pid $(cat "$HERE/qemu.pid"))"
