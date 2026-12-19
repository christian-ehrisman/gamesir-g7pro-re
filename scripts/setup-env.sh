#!/usr/bin/env bash
# Set up the macOS-native GameSir G7 Pro / JieLi BR23 build environment.
# Idempotent: safe to re-run. Everything downloaded lands in gitignored
# toolchains/ and third_party/ directories.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
mkdir -p toolchains third_party cache

PI32_VERSION="0.4.0"
PI32_ARCHIVE="pi32v2-toolchain-${PI32_VERSION}-macos-arm64.tar.gz"
PI32_URL="https://github.com/ParkWardRR/pi32v2-toolchain-macos/releases/download/v${PI32_VERSION}"
SDK_COMMIT="fdc018de81629e21e594d677cf05f87d288be0f0"
SDK_URL="https://github.com/Jieli-Tech/fw-AC63_BT_SDK.git"

sha256() {
  if command -v shasum >/dev/null 2>&1; then
    shasum -a 256 "$1" | awk '{print $1}'
  else
    sha256sum "$1" | awk '{print $1}'
  fi
}

echo "== 1/5 pi32v2 toolchain (pi32d / pi32emu / pi32fw / pi32v2ctl)"
mkdir -p toolchains/pi32v2
if [ ! -x toolchains/pi32v2/pi32d ]; then
  curl -fsSL -A "Mozilla/5.0" -o "toolchains/pi32v2/$PI32_ARCHIVE" "$PI32_URL/$PI32_ARCHIVE"
  curl -fsSL -A "Mozilla/5.0" -o toolchains/pi32v2/SHA256SUMS "$PI32_URL/SHA256SUMS"
  expected=$(awk -v f="$PI32_ARCHIVE" '$2 == f || $2 == "*"f {print $1}' toolchains/pi32v2/SHA256SUMS)
  actual=$(sha256 "toolchains/pi32v2/$PI32_ARCHIVE")
  if [ -n "$expected" ] && [ "$expected" != "$actual" ]; then
    echo "SHA-256 mismatch for $PI32_ARCHIVE: got $actual expected $expected" >&2
    exit 1
  fi
  tar -xzf "toolchains/pi32v2/$PI32_ARCHIVE" --strip-components=1 -C toolchains/pi32v2
fi

if ! toolchains/pi32v2/pi32v2ctl doctor 2>/dev/null | grep -q 'compiler *.*/bin/clang'; then
  toolchains/pi32v2/pi32v2ctl setup
fi
COMPILER_BIN=$(ls -d "$HOME"/.pi32v2/pi32v2-llvm-*/bin 2>/dev/null | sort | tail -1)
if [ -z "${COMPILER_BIN:-}" ]; then
  echo "pi32v2 compiler not found under ~/.pi32v2" >&2
  exit 1
fi
mkdir -p toolchains/jl-toolchain/pi32v2
ln -sfn "$COMPILER_BIN" toolchains/jl-toolchain/pi32v2/bin
echo "   compiler: $COMPILER_BIN"

echo "== 2/5 JieLi BR23 SDK (pinned $SDK_COMMIT)"
if [ ! -d third_party/fw-AC63_BT_SDK/.git ]; then
  mkdir -p third_party/fw-AC63_BT_SDK
  git -C third_party/fw-AC63_BT_SDK init -q
  git -C third_party/fw-AC63_BT_SDK remote add origin "$SDK_URL"
  git -C third_party/fw-AC63_BT_SDK fetch --depth 1 origin "$SDK_COMMIT"
  git -C third_party/fw-AC63_BT_SDK checkout -q FETCH_HEAD
fi
echo "   SDK: $(git -C third_party/fw-AC63_BT_SDK rev-parse HEAD)"

echo "== 3/5 reference repositories"
for repo in muhchaudhary/c2-open-firmware yoyicue/chitu-pro2-cfw ParkWardRR/pi32v2-toolchain-macos kagaimiq/jl-uboot-tool; do
  name=$(basename "$repo")
  if [ ! -d "third_party/$name" ]; then
    git clone --depth 1 -q "https://github.com/$repo.git" "third_party/$name"
  fi
  if [ -d "third_party/$name/.git" ]; then
    echo "   $name: $(git -C "third_party/$name" rev-parse --short HEAD)"
  else
    echo "   $name: present (non-git copy)"
  fi
done

# jl-uboot-tool needs its loader blobs and the Linux SCSI backend.
if [ ! -f third_party/jl-uboot-tool/data/loaderblobs/usb/br23loader.bin ]; then
  mkdir -p third_party/jl-uboot-tool/data/loaderblobs/usb
  curl -fsSL -A "Mozilla/5.0" \
    -o third_party/jl-uboot-tool/data/loaderblobs/usb/br23loader.bin \
    https://raw.githubusercontent.com/kagaimiq/jl-uboot-tool/main/data/loaderblobs/usb/br23loader.bin
fi
if [ ! -f third_party/jl-uboot-tool/scsiio/linuxport.py ]; then
  curl -fsSL -A "Mozilla/5.0" \
    -o third_party/jl-uboot-tool/scsiio/linuxport.py \
    https://raw.githubusercontent.com/kagaimiq/jl-uboot-tool/main/scsiio/linuxport.py
fi

echo "== 4/5 optional Python dependencies for probes"
python3 - <<'PY'
import importlib.util, sys
missing = [m for m in ("yaml", "tqdm", "crcmod") if importlib.util.find_spec(m) is None]
if missing:
    print("   missing host Python modules:", ", ".join(missing),
          "(uv/uvx can supply them, or use the flash VM)")
else:
    print("   host Python modules present")
PY

echo "== 5/5 verification"
toolchains/pi32v2/pi32v2ctl doctor 2>&1 | sed 's/^/   /'
echo "Environment ready. Run: source scripts/env.sh"
