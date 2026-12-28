#!/usr/bin/env bash
# Build the G7 Pro dongle's custom firmware and pack it as a slot B image.
#
#   impl/g7pro-dongle/build.sh                 normal build
#   DG_TEST_RESET_S=45 impl/g7pro-dongle/build.sh   test build: restarts itself every 45 s
#   DG_NO_SEARCH=1 impl/g7pro-dongle/build.sh       an unpaired receiver only searches on `bt pair`
#   DG_HID_GAMEPAD=1 impl/g7pro-dongle/build.sh     HID gamepad (3537:01AC, for macOS) instead of
#                                                   the default XInput gamepad (3537:01AE, Windows)
#
# Work tree: build/work (copies of the c2-open-firmware firmware, the SDK and
# the x86 toolchain; the shared checkouts are never patched). Needs Docker
# (OrbStack: `orb start`). Output: build/dongle-slot.bin, dongle.elf, app.bin.
# Flash: impl/g7pro-dongle/dg.py write impl/g7pro-dongle/build/dongle-slot.bin
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd); ROOT=$(cd "$HERE/../.." && pwd)
B=$HERE/build; W=$B/work; C2=$ROOT/third_party/c2-open-firmware
mkdir -p "$W"
[ -d "$W/tc" ] || cp -R "$ROOT/toolchains/jl-toolchain-linux" "$W/tc"
[ -d "$W/sdk" ] || { cp -R "$ROOT/third_party/fw-AC63_BT_SDK" "$W/sdk.tmp"; git -C "$W/sdk.tmp" checkout -q -- .; rm -rf "$W/sdk.tmp/apps/hid/board/br23/objs"; mv "$W/sdk.tmp" "$W/sdk"; }
rm -rf "$W/c2"; mkdir -p "$W/c2"
git -C "$C2" archive HEAD firmware fw-re | tar -x -C "$W/c2"
FW=$W/c2/firmware
rm -rf "$FW/boards/dongle"; cp -R "$HERE/board" "$FW/boards/dongle"
[ -z "${DG_TEST_RESET_S:-}" ] || sed -i.bak "s/^#define DG_STABLE_MS .*/&\\
#define DG_TEST_RESET_S $DG_TEST_RESET_S/" "$FW/boards/dongle/dongle.h"
[ -z "${DG_NO_SEARCH:-}" ] || sed -i.bak "s/^#define DG_STABLE_MS .*/&\\
#define DG_NO_SEARCH/" "$FW/boards/dongle/dongle.h"
[ -z "${DG_HID_GAMEPAD:-}" ] || sed -i.bak "s/^#define DG_STABLE_MS .*/&\\
#define DG_HID_GAMEPAD/" "$FW/boards/dongle/dongle.h"
cp "$ROOT"/impl/g7pro-fw/src/core/g7_hid.c "$ROOT"/impl/g7pro-fw/include/{g7_hid,g7_input,g7_hal}.h "$FW/src/core/"
python3 - "$FW/src/core/gp_log.c" <<'P'
import sys
p = sys.argv[1]; t = open(p).read()
def r(a, b):
    global t
    assert t.count(a) == 1, a
    t = t.replace(a, b)
r('#define GP_LOG_SIZE     4096            /* power of two */\n', '#include "dg_logring.h"\n')
r('static u8 gp_log_ring[GP_LOG_SIZE];\nstatic volatile u32 gp_log_head, gp_log_tail;',
  '__attribute__((section(".dg_noinit"), aligned(4))) u8 gp_log_ring[GP_LOG_SIZE];\n'
  '__attribute__((section(".dg_noinit"))) volatile u32 gp_log_head, gp_log_tail;')
open(p, 'w').write(t)
P
if ! docker image inspect g7-dongle-build >/dev/null 2>&1; then
  printf 'FROM debian:12\nRUN apt-get -qq update && apt-get -qq install -y make python3 git file\n' |
    docker build -q --platform linux/amd64 -t g7-dongle-build - >/dev/null
fi
docker run --rm -i --platform linux/amd64 -v "$W":/w g7-dongle-build bash -s <<'IN'
set -eu
git config --global --add safe.directory '*'
export BOARD=dongle
bash /w/c2/firmware/sdk/sync.sh /w/sdk | tail -2
printf '#define GP_FW_VERSION "g7dongle"\n#define GP_FW_MAJOR 0\n#define GP_FW_MINOR 1\n#define GP_FW_PATCH 0\n' > /w/sdk/apps/gamepad/src/core/gp_version.h
cd /w/sdk/apps/hid/board/br23
sed -i '/--wrap=get_link_key/d' Makefile
rm -f /w/sdk/cpu/br23/tools/sdk.elf
find objs -path '*gamepad*' -delete 2>/dev/null || true
if ! make TOOL_DIR=/w/tc/pi32v2/bin RUN_POST_SCRIPT=: -j8 > /w/make.log 2>&1 || [ ! -f /w/sdk/cpu/br23/tools/sdk.elf ]; then
  grep -nE "error|undefined|No rule|\*\*\*" /w/make.log | head -40; exit 1
fi
grep -E "gamepad.*warning" /w/make.log || true
T=/w/tc/pi32v2/bin; E=/w/sdk/cpu/br23/tools/sdk.elf
$T/objcopy -O binary -j .text $E /w/text.bin; $T/objcopy -O binary -j .data $E /w/data.bin
cat /w/text.bin /w/data.bin > /w/app.bin
$T/objdump -h $E | awk '$2==".text"{print $4}' > /w/addr
$T/objdump -t $E > /w/syms
cp /w/sdk/cpu/br23/tools/cfg_tool.bin /w/cfg_tool.bin
IN
cp "$W/app.bin" "$W/sdk/cpu/br23/tools/sdk.elf" "$B/"; mv "$B/sdk.elf" "$B/dongle.elf"
awk '/ (gp_log_ring|gp_log_head|gp_log_tail|dg_nv)$/{print $1, $NF}' "$W/syms" > "$B/ram.txt"; cat "$B/ram.txt"
python3 "$HERE/pack.py" "$B/app.bin" "$W/cfg_tool.bin" "0x$(cat "$W/addr")" "$B/dongle-slot.bin"
