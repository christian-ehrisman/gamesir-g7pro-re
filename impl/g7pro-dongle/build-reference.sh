#!/usr/bin/env bash
# Build the UNMODIFIED Cyclone 2 receiver firmware (third_party/c2-open-firmware,
# BOARD=dongle) as a toolchain check. Everything is copied to a work dir, so the
# shared SDK checkout is never patched. Needs Docker (OrbStack) for the x86 tools.
#
#   impl/g7pro-dongle/build-reference.sh <empty-work-dir>
#
# DO NOT FLASH the result to a G7 Pro dongle: its flash layout is the C2's
# (app at 0x11000); the G7 Pro's differs (notes/25).
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
W=${1:?usage: build-reference.sh <empty-work-dir>}
mkdir -p "$W"; W=$(cd "$W" && pwd)
[ -z "$(ls -A "$W")" ] || { echo "$W is not empty" >&2; exit 1; }
cp -R "$ROOT/third_party/c2-open-firmware" "$ROOT/third_party/fw-AC63_BT_SDK" "$W/"
cp -R "$ROOT/toolchains/jl-toolchain-linux" "$W/tc"
git -C "$W/fw-AC63_BT_SDK" checkout -q -- .
docker run --rm -i --platform linux/amd64 -v "$W":/w debian:12 bash -s <<'IN'
set -e
apt-get -qq update >/dev/null; apt-get -qq install -y make python3 git file >/dev/null 2>&1
useradd -m b; chown -R b /w 2>/dev/null || true
su b -c "git config --global --add safe.directory '*'; cd /w/c2-open-firmware && BOARD=dongle SDK=/w/fw-AC63_BT_SDK JL_TOOLCHAIN=/w/tc bash firmware/build.sh" \
  || { tail -40 /w/c2-open-firmware/firmware/build/make.log; exit 1; }
IN
ls -l "$W/c2-open-firmware/firmware/build/"
