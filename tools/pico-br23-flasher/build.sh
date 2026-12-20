#!/bin/sh
# Build the G7 Pro BR23 flasher UF2 using local pico-sdk + ARM GCC (no network).
# Adapted from FM-1 Transporter build instructions; MIT attribution in LICENSE.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)

PICO_SDK_PATH=${PICO_SDK_PATH:-"$ROOT/toolchains/arduino15/packages/rp2040/hardware/rp2040/6.5.0/pico-sdk"}
GCC_DIR=${GCC_DIR:-"$ROOT/toolchains/arduino15/packages/rp2040/tools/pqt-gcc/5.0.0-9576866"}
G7P_PIO_USB_SRC=${G7P_PIO_USB_SRC:-"$ROOT/toolchains/arduino15/user/libraries/Pico-PIO-USB"}

CMAKE=${CMAKE:-/opt/homebrew/bin/cmake}
NINJA=${NINJA:-/opt/homebrew/bin/ninja}
[ -x "$CMAKE" ] || CMAKE=$(command -v cmake)
[ -x "$NINJA" ] || NINJA=$(command -v ninja)

BUILD_DIR=${BUILD_DIR:-"$HERE/build"}

if [ ! -f "$PICO_SDK_PATH/external/pico_sdk_import.cmake" ]; then
    echo "pico-sdk not found at $PICO_SDK_PATH" >&2
    exit 1
fi
if [ ! -x "$GCC_DIR/bin/arm-none-eabi-gcc" ]; then
    echo "arm-none-eabi-gcc not found at $GCC_DIR/bin" >&2
    exit 1
fi
if [ ! -f "$G7P_PIO_USB_SRC/src/pio_usb.c" ] && [ ! -f "$G7P_PIO_USB_SRC/pio_usb.c" ]; then
    echo "Pico-PIO-USB source not found at $G7P_PIO_USB_SRC" >&2
    exit 1
fi

"$CMAKE" -S "$HERE" -B "$BUILD_DIR" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DPICO_SDK_PATH="$PICO_SDK_PATH" \
    -DPICO_TOOLCHAIN_PATH="$GCC_DIR" \
    -DG7P_PIO_USB_SRC="$G7P_PIO_USB_SRC" \
    -DCMAKE_MAKE_PROGRAM="$NINJA"

"$CMAKE" --build "$BUILD_DIR" --parallel

echo "Built:"
ls -l "$BUILD_DIR"/*.uf2
shasum -a 256 "$BUILD_DIR"/*.uf2
