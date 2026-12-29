#!/usr/bin/env bash
# Convenience wrapper around jl-uboot-tool inside the Alpine flash VM.
# Device: controller in BR23 UBOOT mode (USB 4c4a:2342, BR23 UBOOT1.00).
#
#   flash.sh dump <host-out.bin> [addr] [len]   read flash to host file (default 0 0x100000)
#   flash.sh write <host-in.bin> [addr]        write slot-B image at addr (guarded to [0x86000,0xFC000))
#   flash.sh write-verify <in> [addr]          same + full 1 MiB read-back vs image/stock (FLASH_READBACK_OUT=path keeps it)
#   flash.sh reset                              reset chip back to app firmware
#   flash.sh tool '<jluboottool args>'          run jluboottool with raw args
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
source "$HERE/common.sh"

cmd=${1:-}
shift || true
JLT="doas python3 jluboottool.py --chip br23 --device /dev/sg0"
# The Alpine virt kernel has usb-storage built in but sg as a module; load it
# and make /dev/sg* accessible to the dev user before running jl-uboot-tool.
PREP="doas sh -c 'modprobe sg 2>/dev/null || true'; for i in 1 2 3 4 5 6 7 8 9 10; do [ -e /dev/sg0 ] && break; sleep 0.2; done; test -e /dev/sg0"

run_in_vm() { "$HERE/vm-run.sh" --usb "$@"; }

case "$cmd" in
    dump)
        out=${1:?usage: flash.sh dump <host-out.bin> [addr] [len]}
        addr=${2:-0}
        len=${3:-0x100000}
        TMP=$(mktemp -d)
        trap 'rm -rf "$TMP"' EXIT
        # Keep the VM alive through the scp; stopping it right after the read
        # closes the connection (and resets the controller).
        if ! vm_running; then "$HERE/vm-start.sh" --usb; fi
        trap 'rm -rf "$TMP"; "$HERE/vm-stop.sh" >/dev/null 2>&1 || true' EXIT
        vm_ssh "$PREP; cd ~/jl-uboot-tool && $JLT 'read $addr $len /tmp/flash-dump.bin'; doas chmod 644 /tmp/flash-dump.bin"
        vm_scp dev@127.0.0.1:/tmp/flash-dump.bin "$TMP/flash-dump.bin"
        cp "$TMP/flash-dump.bin" "$out"
        echo "wrote $out ($(wc -c < "$out") bytes)"
        ;;
    write|write-verify)
        in=${1:?usage: flash.sh write|write-verify <host-in.bin> [addr]}
        addr=${2:-0}
        [ -f "$in" ] || { echo "no such file: $in" >&2; exit 1; }
        # Hard Pre-Flash Safety Gate (AGENTS.md): app slots only, A+B
        # [0x11000,0xFC000).  jluboottool erases [addr&~0xFFF,
        # roundup4k(addr+len)) (64 KiB blocks only when 64K-aligned and fully
        # inside), so a 4K-aligned addr with addr+len <= 0xFC000 never touches
        # boot chain/VM/BTIF/key_mac.  A slot-B write (addr 0x86000) also
        # zeroes slot A's first sector afterwards, so B is the only bootable
        # slot whatever an over-the-air update left in A (include/g7_ota.h).
        len=$(wc -c < "$in" | tr -d ' ')
        a=$((addr)); e=$(( (a + len + 0xFFF) & ~0xFFF ))
        if [ $((a & 0xFFF)) -ne 0 ] || [ "$a" -lt $((0x11000)) ] || [ "$e" -gt $((0xFC000)) ] || [ "$len" -eq 0 ]; then
            printf 'REFUSED: write [0x%x,0x%x) outside the app slots [0x11000,0xFC000) or unaligned\n' "$a" "$e" >&2
            exit 3
        fi
        zero_a=0; [ "$a" -eq $((0x86000)) ] && zero_a=1
        BK="$ROOT/binaries/g7pro-official/backups/controller-v255-full-flash.bin"
        want=e158b1b4f264257bd62555f9d53393661d88e289457e773868d870e3f640bc16
        got=$(shasum -a 256 "$BK" 2>/dev/null | cut -d' ' -f1)
        [ "$got" = "$want" ] || { echo "REFUSED: stock backup sha256 mismatch ($got)" >&2; exit 3; }
        printf 'slot write: erase+write [0x%x,0x%x) (%d bytes)%s\n' "$a" "$e" "$len" \
            "$([ "$zero_a" = 1 ] && echo ', then zero slot A sector [0x11000,0x12000)')"
        # Start VM once, copy image, run write (+ full read-back), same session.
        if ! vm_running; then "$HERE/vm-start.sh" --usb; fi
        TMP=$(mktemp -d)
        trap 'rm -rf "$TMP"; "$HERE/vm-stop.sh" >/dev/null 2>&1 || true' EXIT
        # Wrong-chip guard: the dongle also enumerates as "BR23 UBOOT1.00".
        # Read the first 4 KiB (boot header, never written) and require it to
        # equal the controller's stock backup before any erase/write.
        vm_ssh "$PREP; cd ~/jl-uboot-tool && $JLT 'read 0 0x1000 /tmp/flash-hdr.bin' && doas chmod 644 /tmp/flash-hdr.bin"
        vm_scp dev@127.0.0.1:/tmp/flash-hdr.bin "$TMP/hdr.bin"
        if ! cmp -s "$TMP/hdr.bin" <(head -c 4096 "$BK"); then
            echo "REFUSED: flash [0,0x1000) does not match the controller backup (wrong chip? the dongle is also BR23 UBOOT)" >&2
            exit 3
        fi
        echo "chip check: boot header == controller backup"
        vm_scp "$in" dev@127.0.0.1:/tmp/flash-write.bin
        zcmd=true
        if [ "$zero_a" = 1 ]; then
            head -c 4096 /dev/zero > "$TMP/zero4k.bin"
            vm_scp "$TMP/zero4k.bin" dev@127.0.0.1:/tmp/zero4k.bin
            zcmd="$JLT 'write 0x11000 /tmp/zero4k.bin'"
        fi
        if [ "$cmd" = write ]; then
            vm_ssh "$PREP; cd ~/jl-uboot-tool && $JLT 'write $addr /tmp/flash-write.bin' && $zcmd"
        else
            vm_ssh "$PREP; cd ~/jl-uboot-tool && $JLT 'write $addr /tmp/flash-write.bin' && $zcmd && $JLT 'read 0 0x100000 /tmp/flash-rb.bin' && doas chmod 644 /tmp/flash-rb.bin"
            vm_scp dev@127.0.0.1:/tmp/flash-rb.bin "$TMP/rb.bin"
            out=${FLASH_READBACK_OUT:-}
            [ -n "$out" ] && cp "$TMP/rb.bin" "$out"
            python3 - "$TMP/rb.bin" "$BK" "$in" "$a" "$zero_a" <<'PY'
import sys
rb, bk, img = (open(p, 'rb').read() for p in sys.argv[1:4])
a = int(sys.argv[4]); e = a + len(img); e4 = (e + 0xFFF) & ~0xFFF
zero_a = sys.argv[5] == "1"
ok = len(rb) == 0x100000
for name, lo, hi in (("boot chain", 0, 0x11000), ("VM", 0xFC000, 0xFE000),
                     ("BTIF", 0xFE000, 0xFF000), ("key_mac", 0xFF000, 0x100000)):
    same = rb[lo:hi] == bk[lo:hi]; ok &= same
    print(f"readback {name:10s} [{lo:#07x},{hi:#07x}) {'== stock' if same else 'DIFFERS FROM STOCK'}")
same = rb[a:e] == img; ok &= same
print(f"readback slot       [{a:#07x},{e:#07x}) {'== image' if same else 'DIFFERS FROM IMAGE'}")
if zero_a:
    z = rb[0x11000:0x12000] == bytes(0x1000); ok &= z
    print(f"readback slot A hdr [0x11000,0x12000) {'zeroed (inactive)' if z else 'NOT ZEROED'}")
tail = rb[e:e4] == b"\xff" * (e4 - e); ok &= tail
print(f"readback slot tail  [{e:#07x},{e4:#07x}) {'erased' if tail else 'NOT ERASED'}")
print("READBACK VERIFY", "OK" if ok else "FAILED")
sys.exit(0 if ok else 4)
PY
        fi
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
