#!/usr/bin/env bash
# Stable entrypoint for the GameSir G7 Pro build/test/flash toolchain.
# All agents and humans should prefer this over ad-hoc commands.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
# shellcheck source=/dev/null
source "$ROOT/scripts/env.sh" >/dev/null

usage() {
    cat <<'EOF'
Usage: scripts/g7.sh <command> [args]

  setup                 Install/verify toolchain, compiler, SDK, refs (idempotent)
  status                Print toolchain paths, versions and backup check
  test                  Run host unit tests (ASan/UBSan)
  emu-test              Build emu image and run pi32emu smoke + ELF safety assertions
  preflight-flash       Full pre-flash gate: test + emu-test + target ELF audit + image-check
  bt-link-check         Link-check full btstack+btctrler stack against app slot
  build                 Cross-build impl/g7pro-fw (ELF + raw bin)
  pack                  Run pre-flash gate and pack slot B (g7pro-flash.bin + g7pro-slot.bin)
  image-check           Offline packer checks: stock verify, byte-identical roundtrip, pack+verify
  clean                 Clean impl/g7pro-fw build output
  disasm [file]         pi32d stats + pi32fw info on raw firmware (default: stock app.bin)
  emu [args...]         Run pi32emu (e.g. emu impl/g7pro-fw/build/g7pro.elf --steps 100)
  vm-build              One-time Alpine flash VM build
  vm-run '<cmd>'        Run a command inside the on-demand flash VM
  vm-dump <out> [a] [n] Dump controller flash (UBOOT mode) to host file
  vm-write <in> [addr]  Write a slot image (guarded to [0x11000,0xFC000), UBOOT mode; 0x86000 also zeroes slot A)
  dev-cycle [--cmd C]... [--seconds N] [--no-flash]
                        Mac-only loop: preflight -> CDC boot -> guarded slot-B
                        write + full read-back verify -> firmware -> CDC cmds;
                        log in $TMPDIR/opencode/g7-dev-*.log
  vm-reset              Reset controller from UBOOT back to firmware
  ui [prompt...]        Serve tools/g7-workbench/index.html on localhost:8765 and open in Chrome
  track ['seq=..&cpd=..'] Gyro tracking test page (tools/g7-workbench/track.html); results
                        saved to $TMPDIR/opencode/g7-track-*.json
  ui-prompt '<text>'    Open the G7 Workbench with a visual step-by-step operator input prompt
                        (e.g. scripts/g7.sh ui-prompt "rotate the sticks twice then A and then B")
  config <cmd> [...]    Button/layer/gyro settings over USB (tools/g7-config, skill g7-config):
                        vocab | show | plan EDITS.json | apply | undo | history

UBOOT mode: hold Xbox(Menu/Logo)+Menu while plugging USB-C; device = 4c4a:2342.
EOF
}

cmd=${1:-help}
shift || true

case "$cmd" in
    setup)
        "$ROOT/scripts/setup-env.sh"
        ;;
    status)
        echo "root        : $ROOT"
        echo "pi32 tools  : $PI32_DIR"
        echo "compiler    : $PI32_TOOLCHAIN_BIN"
        echo "SDK         : $JL_SDK"
        "$PI32_TOOLCHAIN_BIN/pi32v2-clang" --version | head -2
        for f in pi32d pi32emu pi32fw pi32v2ctl; do
            printf '%-12s: %s\n' "$f" "$(command -v "$f" || echo MISSING)"
        done
        backup="$ROOT/binaries/g7pro-official/backups/controller-v255-full-flash.bin"
        if [ -f "$backup" ]; then
            echo "backup      : $backup"
            shasum -a 256 "$backup" | awk '{print "              sha256=" $1}'
        else
            echo "backup      : MISSING ($backup)"
        fi
        ;;
    test)
        make -C "$ROOT/impl/g7pro-fw" test
        ;;
    emu-test)
        make -C "$ROOT/impl/g7pro-fw" emu-test
        ;;
    preflight-flash)
        make -C "$ROOT/impl/g7pro-fw" pre-flash-check image-check
        slot="$ROOT/impl/g7pro-fw/build/g7pro-slot.bin"
        echo "=== Pre-flash gate PASSED ==="
        shasum -a 256 "$slot"
        echo "REMINDER: Before flashing live hardware, confirm recovery entry (CDC 'boot'"
        echo "or Home+Options combo, or verified Pico USB_KEY 'info' probe) works."
        ;;
    bt-link-check)
        make -C "$ROOT/impl/g7pro-fw" bt-link-check
        ;;
    build)
        make -C "$ROOT/impl/g7pro-fw" fw
        ;;
    pack)
        make -C "$ROOT/impl/g7pro-fw" pack
        ;;
    image-check)
        make -C "$ROOT/impl/g7pro-fw" image-check
        ;;
    clean)
        make -C "$ROOT/impl/g7pro-fw" clean
        ;;
    disasm)
        f=${1:-$ROOT/binaries/g7pro-official/extracted/controller-v255/dec/app.bin}
        [ -f "$f" ] || { echo "no such file: $f" >&2; exit 1; }
        echo "== $f"
        pi32fw info "$f" 2>/dev/null || true
        echo "---"
        pi32d --stats "$f" 2>&1 | head -40
        ;;
    emu)
        exec pi32emu "$@"
        ;;
    vm-build)
        "$ROOT/impl/flash-vm/build-vm.sh"
        ;;
    vm-run)
        [ $# -ge 1 ] || { echo "usage: scripts/g7.sh vm-run [--usb] '<command>'" >&2; exit 2; }
        "$ROOT/impl/flash-vm/vm-run.sh" "$@"
        ;;
    vm-dump)
        "$ROOT/impl/flash-vm/flash.sh" dump "$@"
        ;;
    vm-write)
        echo "WARNING: writing flash requires a verified full backup." >&2
        "$ROOT/impl/flash-vm/flash.sh" write "$@"
        ;;
    dev-cycle)
        exec "$ROOT/scripts/g7-dev-cycle.sh" "$@"
        ;;
    vm-reset)
        "$ROOT/impl/flash-vm/flash.sh" reset
        ;;
    ui)
        exec "$ROOT/scripts/g7-ui.sh" open "$@"
        ;;
    config)
        exec node "$ROOT/tools/g7-config/g7-config.js" "$@"
        ;;
    ui-prompt)
        exec "$ROOT/scripts/g7-ui.sh" prompt "$@"
        ;;
    track)
        exec "$ROOT/scripts/g7-ui.sh" track "$@"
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
