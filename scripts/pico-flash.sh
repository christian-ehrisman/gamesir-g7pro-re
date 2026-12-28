#!/usr/bin/env bash
# Deterministic entrypoint for the standalone Raspberry Pi Pico BR23 flasher
# (tools/pico-br23-flasher + tools/g7p.py).
# Prefer this wrapper over ad-hoc python/picotool/serial invocations.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
FLASHER_DIR="$ROOT/tools/pico-br23-flasher"
G7P="$FLASHER_DIR/tools/g7p.py"
UF2_FULL="$FLASHER_DIR/build/g7p_br23_flasher.uf2"
UF2_HOSTONLY="$FLASHER_DIR/build/g7p_br23_flasher_hostonly.uf2"
DEFAULT_SLOT="$ROOT/impl/g7pro-fw/build/g7pro-slot.bin"
BACKUP="$ROOT/binaries/g7pro-official/backups/controller-v255-full-flash.bin"
BACKUP_SHA256="e158b1b4f264257bd62555f9d53393661d88e289457e773868d870e3f640bc16"
LOADER="$ROOT/third_party/jl-uboot-tool/data/loaderblobs/usb/br23loader.bin"
LOADER_SHA256="7384429e33ee1f340fbffe46aa928a0099c163e1374a40f6f9f27468a6f16ddf"

LOG_DIR="${G7P_LOG_DIR:-${TMPDIR:-/tmp}/opencode}"
mkdir -p "$LOG_DIR"

run_g7p() {
    uv run --with pyserial python -u "$G7P" "$@"
}

usage() {
    cat <<'EOF'
Usage: scripts/pico-flash.sh <command> [args...]

  status                Check backup/loader/UF2 hashes, USB/BOOTSEL state, and Pico status
  test                  Run stdlib unit tests for g7p protocol/CRC/BOOTSEL/info helpers
  build                 Build g7p_br23_flasher.uf2 + hostonly UF2 offline and print SHA-256s
  bootsel [args...]     Enter Pico BOOTSEL (1200-baud CDC0 touch), copy UF2, wait for PONG
  ping                  Verify Pico data CDC1 answers PONG
  info [args...]        Non-destructive BR23 loader upload + chip_key/flash_id check (tees CDC0)
  stage [slot.bin]      Stage br23loader.bin + slot-B image (default: build/g7pro-slot.bin)
  flash [args...]       Trigger forced USB_KEY auto-flash and poll to DONE/FAILED (tees CDC0)
  clear                 Clear Pico storage header to EMPTY (keeps staged XIP loader/image bytes)
  rekey [args...]       Reboot Pico into forced USB_KEY mode

Default console logs are saved under $TMPDIR/opencode/g7p-<cmd>.log unless --console-log is given.
EOF
}

check_file_sha256() {
    local label="$1" path="$2" want="$3"
    if [ ! -f "$path" ]; then
        echo "MISSING $label: $path" >&2
        return 1
    fi
    local got
    got="$(shasum -a 256 "$path" | awk '{print $1}')"
    printf '%-14s: %s\n                sha256=%s (%s)\n' \
        "$label" "$path" "$got" "$([ "$got" = "$want" ] && echo OK || echo MISMATCH)"
    [ "$got" = "$want" ]
}

cmd=${1:-help}
shift || true

case "$cmd" in
    status)
        echo "root          : $ROOT"
        echo "flasher       : $FLASHER_DIR"
        echo "console logs  : $LOG_DIR"
        check_file_sha256 "stock backup" "$BACKUP" "$BACKUP_SHA256"
        check_file_sha256 "br23loader" "$LOADER" "$LOADER_SHA256"
        for uf2 in "$UF2_FULL" "$UF2_HOSTONLY"; do
            if [ -f "$uf2" ]; then
                printf '%-14s: %s\n                sha256=%s\n' \
                    "$(basename "$uf2" .uf2)" "$uf2" "$(shasum -a 256 "$uf2" | awk '{print $1}')"
            else
                printf '%-14s: NOT BUILT (%s)\n' "$(basename "$uf2" .uf2)" "$uf2"
            fi
        done
        if [ -f "$DEFAULT_SLOT" ]; then
            printf '%-14s: %s\n                sha256=%s\n' \
                "slot image" "$DEFAULT_SLOT" "$(shasum -a 256 "$DEFAULT_SLOT" | awk '{print $1}')"
        else
            printf '%-14s: NOT PACKED (%s)\n' "slot image" "$DEFAULT_SLOT"
        fi
        if [ -f "/Volumes/RPI-RP2/INFO_UF2.TXT" ]; then
            echo "usb state     : RPI-RP2 BOOTSEL volume mounted at /Volumes/RPI-RP2"
        else
            run_g7p status || echo "usb state     : Pico data CDC port not currently reachable"
        fi
        ;;
    test)
        python3 -m unittest discover -s "$FLASHER_DIR/tests" -v
        ;;
    build)
        sh "$FLASHER_DIR/build.sh"
        ;;
    bootsel)
        if [ ! -f "$UF2_FULL" ]; then
            echo "UF2 not built yet; building first..."
            sh "$FLASHER_DIR/build.sh"
        fi
        run_g7p bootsel "$@"
        ;;
    ping)
        run_g7p ping "$@"
        ;;
    info)
        log="$LOG_DIR/g7p-info.log"
        echo "Console tee   : $log"
        run_g7p info --console-log "$log" "$@"
        ;;
    stage)
        img="${1:-$DEFAULT_SLOT}"
        if [ $# -ge 1 ]; then
            shift
        fi
        [ -f "$img" ] || { echo "slot image not found: $img (run 'scripts/g7.sh pack' first)" >&2; exit 1; }
        run_g7p stage --image "$img" "$@"
        ;;
    flash)
        log="$LOG_DIR/g7p-flash.log"
        echo "Console tee   : $log"
        run_g7p flash --console-log "$log" "$@"
        ;;
    clear)
        run_g7p clear "$@"
        ;;
    rekey)
        run_g7p rekey "$@"
        ;;
    help|-h|--help)
        usage
        ;;
    *)
        echo "unknown command: $cmd" >&2
        usage >&2
        exit 2
        ;;
esac
