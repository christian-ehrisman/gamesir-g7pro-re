#!/usr/bin/env bash
# Build usbkey_pico.ino for Raspberry Pi Pico with a local arduino-cli.
# Usage: tools/usbkey-pico/build.sh [fqbn]
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
SKETCH_DIR="$ROOT/tools/usbkey-pico"
BUILD_DIR="$SKETCH_DIR/build"
FQBN="${1:-rp2040:rp2040:rpipico}"

CLI="${ARDUINO_CLI:-}"
if [ -z "$CLI" ]; then
    if [ -x "$ROOT/toolchains/arduino-cli/arduino-cli" ]; then
        CLI="$ROOT/toolchains/arduino-cli/arduino-cli"
    elif command -v arduino-cli >/dev/null 2>&1; then
        CLI="$(command -v arduino-cli)"
    else
        echo "arduino-cli not found; install it or set ARDUINO_CLI" >&2
        exit 1
    fi
fi

if [ -d "$ROOT/toolchains/arduino15" ]; then
    export ARDUINO_DIRECTORIES_DATA="$ROOT/toolchains/arduino15"
    export ARDUINO_DIRECTORIES_DOWNLOADS="$ROOT/toolchains/arduino15/staging"
    export ARDUINO_DIRECTORIES_USER="$ROOT/toolchains/arduino15/user"
fi

mkdir -p "$BUILD_DIR"
"$CLI" compile \
    --fqbn "$FQBN" \
    --build-path "$BUILD_DIR" \
    --warnings all \
    "$SKETCH_DIR"
ls -lh "$BUILD_DIR"/*.uf2 2>/dev/null || true
