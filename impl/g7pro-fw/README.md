# GameSir G7 Pro custom firmware (skeleton)

Goal: on-device AC695X/BR23 firmware giving keyboard + mouse + gamepad HID
over Bluetooth and parity on wired/dongle, including a QMK-like
layers/remap/macro engine, flashable through the stock boot chain.

This directory is the initial build/test skeleton; drivers and the board
map get filled in from stock 2.55 disassembly (`notes/02-*`).

## Layout

```
Makefile                 host tests + pi32v2 cross-build
ld/br23-g7pro.ld         minimal BR23 XIP linker script (expand for full SDK)
src/startup.S            XIP entry at 0x01E000C0
src/main.c               bring-up skeleton
src/hal_stub.c           placeholder target HAL
src/core/g7_input.c      profile/remap + HID output mapping (host-testable)
src/core/g7_keys.c       key scan mapping, hat table, debounce tracker
src/core/g7_hid.c        stock HID descriptors + gamepad/keyboard/consumer/mouse reports
src/core/g7_trigger.c    hall-trigger transform, 8-sample filter, curve/remap pipeline
src/core/g7_action.c     stock remap action-byte decoder -> HID bindings
src/core/g7_store.c      VM TLV records, CRCs, flash layout/preserve map
include/g7_board.h       recovered pin/channel map (motors, RGB SPI1, UART2, I2C, ADC)
include/g7_input.h       logical inputs, bindings, output report struct
include/g7_keys.h        key1/key2 electrical map, logical IDs, debounce state
include/g7_hid.h         HID descriptor/report sizes and encoders
include/g7_trigger.h     trigger config offsets, filter state, curve API
include/g7_action.h      stock action-byte decode tables and binding mapping
include/g7_store.h       VM/syscfg record format, flash offsets, CRCs
include/g7_hal.h         HAL boundary (time/input/store/log)
tests/test_input.c       host unit tests (ASan/UBSan)
tests/test_board.c       board-map constant checks
tests/test_keys.c        key mapping / debounce tests
tests/test_hid.c         HID descriptor/report tests
tests/test_trigger.c     trigger transform/filter/curve tests
tests/test_action.c      remap action decode + end-to-end binding tests
tests/test_store.c       VM record/store + CRC + flash-preserve tests
```

## Host tests (fast, no hardware)

```sh
cd impl/g7pro-fw
make test
```

Tests compile the hardware-independent core with the Mac compiler and
sanitizers. New logic (HID descriptors/reports, QMK-like layers/macros,
configuration protocol, storage records) should be testable here first.

## Cross-build (pi32v2)

One-time environment setup from the repo root:

```sh
scripts/setup-env.sh        # toolchain, compiler, SDK, reference repos
source scripts/env.sh
```

Then:

```sh
cd impl/g7pro-fw
make fw                     # build/g7pro.elf + build/g7pro.bin
make disasm                 # ELF headers + disassembly
```

`pi32d`/`pi32emu`/`pi32fw` and JieLi's `pi32v2-clang`/`ld.lld`/`objcopy` are
on PATH after sourcing `scripts/env.sh`.

## Next milestones

1. Port stock 2.55 board init from the recovered pin/channel map
   (`include/g7_board.h`, `notes/07-stock-firmware-re-map.md` §4.1/§4.1.1);
   validate each line on hardware before enabling a driver.
2. Replace `src/hal_stub.c` with SDK-backed drivers: buttons, sticks (UART2
   hjc723), Hall triggers (ADC slots), IMU (I²C), rumble (MCPWM), LEDs (SPI1
   RGB + PA5 PLED), flash store, USB, Bluetooth Classic HID.
3. Expand `ld/br23-g7pro.ld` with full SDK sections (BT controller/stack,
   ram_code, VM/BTIF) and integrate the SDK's prebuilt LLVM bitcode archives
   via LTO, as validated by the chitu-pro2-cfw reference on this machine.
4. Package as raw flash image / `.ufw` for the G7 Pro v2.55 layout; flash via
   `impl/flash-vm` (on-demand Alpine VM) or `cpc`, verify, keep backup.
