#!/usr/bin/env bash
# Mac-only G7 Pro iterate loop (no Pico, no pinhole):
#   preflight-flash -> CDC `boot` -> UBOOT 4c4a:2342 -> guarded slot-B vm write
#   + full read-back verify -> controller resets into firmware -> wait for
#   /dev/cu.usbmodemG7PRO* -> capture boot log -> optional CDC command -> log.
#
# usage: scripts/g7.sh dev-cycle [--cmd '<cdc cmd>'] [--seconds N] [--no-flash]
#   --cmd       CDC command sent after boot (e.g. btstart); may be repeated
#   --seconds   capture time after each command (default 15)
#   --no-flash  skip preflight/write; only (re)capture log + commands
# Logs: $TMPDIR/opencode/g7-dev-<timestamp>.log (+ read-back .bin)
#
# Exit codes: 0 ok, 2 usage, 3 safety refusal, 4 read-back mismatch,
#             5 controller in neither firmware nor UBOOT (ask the user to
#               pinhole + Home), 6 timed out waiting for firmware after write.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
CDC="$ROOT/probes/g7_cdc.py"
SLOT="$ROOT/impl/g7pro-fw/build/g7pro-slot.bin"
LOGDIR="${TMPDIR:-/tmp}/opencode"
mkdir -p "$LOGDIR"
TS=$(date +%Y%m%d-%H%M%S)
LOG="$LOGDIR/g7-dev-$TS.log"
cmds=()
secs=15
flash=1
while [ $# -gt 0 ]; do
    case "$1" in
        --cmd) cmds+=("${2:?--cmd needs a value}"); shift 2 ;;
        --seconds) secs=${2:?}; shift 2 ;;
        --no-flash) flash=0; shift ;;
        *) echo "unknown arg: $1" >&2; exit 2 ;;
    esac
done

say() { echo "[dev-cycle] $*" | tee -a "$LOG"; }
cdc_port() { ls /dev/cu.usbmodemG7PRO* 2>/dev/null | head -1 || true; }
in_uboot() { ioreg -p IOUSB -l -w0 2>/dev/null | grep -q 'UBOOT1.00'; }
wait_for() {  # wait_for <seconds> <predicate>
    local t=$1; shift
    for _ in $(seq 1 "$t"); do "$@" && return 0; sleep 1; done
    return 1
}
have_port() { [ -n "$(cdc_port)" ]; }

if [ "$flash" = 1 ]; then
    say "preflight-flash"
    "$ROOT/scripts/g7.sh" preflight-flash >>"$LOG" 2>&1 || { say "preflight FAILED (see $LOG)"; exit 3; }
    say "slot $(shasum -a 256 "$SLOT" | cut -d' ' -f1) crc32 $(python3 -c "import zlib,sys;print('%08X'%zlib.crc32(open(sys.argv[1],'rb').read()))" "$SLOT")"

    if ! in_uboot; then
        port=$(cdc_port)
        if [ -z "$port" ]; then
            say "controller is neither in firmware (no /dev/cu.usbmodemG7PRO*) nor in UBOOT."
            say "ASK USER: rear pinhole ~1-2 s, then hold Home/Logo ~2 s until the amber ring turns white (on the Mac)."
            exit 5
        fi
        say "CDC boot via $port"
        python3 "$CDC" --port "$port" --seconds 1 --send boot >>"$LOG" 2>&1 || true
        wait_for 20 in_uboot || { say "no UBOOT after CDC boot"; have_port && exit 6 || exit 5; }
    fi
    say "UBOOT 4c4a:2342 present; guarded write + read-back"
    set +e
    FLASH_READBACK_OUT="$LOGDIR/g7-dev-$TS-readback.bin" \
        "$ROOT/impl/flash-vm/flash.sh" write-verify "$SLOT" 0x86000 2>&1 \
        | tr '\r' '\n' | grep -vE '(Erasing|Writing|Reading):.*%\|' | tee -a "$LOG"
    rc=${PIPESTATUS[0]}
    set -e
    [ "$rc" = 0 ] || { say "write-verify FAILED rc=$rc"; exit "$rc"; }
    grep -q 'READBACK VERIFY OK' "$LOG" || { say "no READBACK VERIFY OK line"; exit 4; }
fi

say "waiting for firmware CDC"
if ! wait_for 40 have_port; then
    in_uboot && { say "controller stuck in UBOOT; trying flash.sh reset"; "$ROOT/impl/flash-vm/flash.sh" reset >>"$LOG" 2>&1 || true; wait_for 30 have_port || true; }
fi
port=$(cdc_port)
if [ -z "$port" ]; then
    in_uboot && { say "controller in UBOOT, not firmware (crash-loop guard?)"; exit 6; }
    say "controller neither in firmware nor UBOOT. ASK USER: pinhole + Home/Logo."
    exit 5
fi
sleep 1
say "boot log ($port)"
python3 "$CDC" --port "$port" --seconds 4 --send help 2>&1 | tee -a "$LOG" || true
for c in "${cmds[@]+"${cmds[@]}"}"; do
    say "cmd: $c"
    port=$(cdc_port)
    [ -n "$port" ] || wait_for 20 have_port || { say "CDC gone"; break; }
    port=$(cdc_port)
    python3 "$CDC" --port "$port" --seconds "$secs" --send "$c" 2>&1 | tee -a "$LOG" || true
done
say "log: $LOG"
