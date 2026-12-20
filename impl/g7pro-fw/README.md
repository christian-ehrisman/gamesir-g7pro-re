# GameSir G7 Pro custom firmware

Goal: on-device AC695X/BR23 firmware giving keyboard + mouse + gamepad HID
over Bluetooth and parity on wired/dongle, including a QMK-like
layers/remap/macro engine, flashable through the stock boot chain.

This directory now cross-builds a clean-room firmware image against the
prebuilt JieLi BR23 SDK runtime (Apache-2.0 `fw-AC63_BT_SDK` LLVM bitcode
archives) with the native macOS pi32v2 clang 23 toolchain. The boot path
reaches the SDK RTOS scheduler; board drivers are added incrementally from
the recovered stock v2.55 map (`notes/07-stock-firmware-re-map.md` §4 and
`notes/08-sdk-target-bringup.md`).

## Layout

```
Makefile                     host tests + SDK-backed pi32v2 cross-build
ld/br23-g7pro.ld             full BR23 SDK section layout for G7 Pro
src/target/startup.S         XIP entry at 0x01E000C0 (stock boot contract)
src/target/crt_init.c        .ram_code/.data copy, .bss clear, boot_info_init
src/target/app_main.c        main, inlined SDK setup, app_core task, power param
src/target/board.c           PA5 PLED init + 5-phase key scan (SDK GPIO/P33)
src/target/sdk_glue.c        LTO constants, log tags, btif/task tables, hooks
src/target/sdk_wraps.c       --wrap shims: strip .ram_code alias on stored ptrs
src/target/libc_shim.c       freestanding libc for pi32emu smoke builds only
src/core/g7_input.c          profile/remap + HID output mapping (host-testable)
src/core/g7_keys.c           key scan mapping, hat table, debounce tracker
src/core/g7_hid.c            stock HID descriptors + gamepad/keyboard/consumer/mouse reports
src/core/g7_trigger.c        hall-trigger transform, 8-sample filter, curve/remap pipeline
src/core/g7_action.c         stock remap action-byte decoder -> HID bindings
src/core/g7_store.c          VM TLV records, CRCs, flash layout/preserve map
include/g7_board.h           recovered pin/channel map (motors, RGB SPI1, UART2, I2C, ADC)
include/g7_input.h           logical inputs, bindings, output report struct
include/g7_keys.h            key1/key2 electrical map, logical IDs, debounce state
include/g7_hid.h             HID descriptor/report sizes and encoders
include/g7_trigger.h         trigger config offsets, filter state, curve API
include/g7_action.h          stock action-byte decode tables and binding mapping
include/g7_store.h           VM/syscfg record format, flash offsets, CRCs
include/g7_hal.h             HAL boundary (time/input/store/log)
tests/test_input.c           host unit tests (ASan/UBSan)
tests/test_board.c           board-map constant checks
tests/test_keys.c            key mapping / debounce tests
tests/test_hid.c             HID descriptor/report tests
tests/test_trigger.c         trigger transform/filter/curve tests
tests/test_action.c          remap action decode + end-to-end binding tests
tests/test_store.c           VM record/store + CRC + flash-preserve tests
```

## Host tests (fast, no hardware)

```sh
cd impl/g7pro-fw
make test
```

Tests compile the hardware-independent core with the Mac compiler and
sanitizers. New logic (HID descriptors/reports, QMK-like layers/macros,
configuration protocol, storage records) should be testable here first.

## Cross-build (pi32v2 + SDK RTOS)

One-time environment setup from the repo root:

```sh
scripts/setup-env.sh        # toolchain, compiler, SDK, reference repos
source scripts/env.sh
```

Then:

```sh
cd impl/g7pro-fw
make fw                     # build/g7pro.elf + build/g7pro.bin (flashable image)
make emu-fw                 # build/g7pro-emu.elf (adds libc_shim for pi32emu)
make disasm                 # ELF headers + disassembly
```

`make fw` links our objects with `system.a`, `cpu.a`,
`libclang_rt.builtins.a`, uses `ld/br23-g7pro.ld`, and wraps
`request_irq`/`xTaskCreate` so `.ram_code` pointers are stored as physical
SRAM addresses (`0x02xxxxxx → 0x00xxxxxx`).

`pi32d`/`pi32emu`/`pi32fw` and JieLi's `pi32v2-clang`/`ld.lld`/`objcopy` are
on PATH after sourcing `scripts/env.sh`.

## Current milestone status

- [x] Host-testable core: keys, HID, triggers, remap actions, VM store.
- [x] Full SDK section linker script + LTO link of SDK RTOS (`system.a`,
  `cpu.a`, builtins) with clean-room glue; `main` boots through
  `os_init`/setup/sys_timer/task_create/os_start.
- [x] Disassembly confirms `task_create(g7_app_core_task, "app_core")` and
  wrapped `request_irq`/`xTaskCreate`; no flash/VM/BTIF writes on this path.
- [x] Minimal board bring-up: PA5 PLED init from stock `pwm_led_init()`
  (`JL_PLED` CON3=0x50, P33 0xa6=2, SDK GPIO PA5 output high) and 1 Hz
  heartbeat; verified in patched `pi32emu` (no traps over 2M steps, PA5 OUT
  toggles 0x00/0x20).
- [x] Key-scan bring-up: stock 5-phase scan/P33 PR0/PR1/direct pins decoded in
  `g7_keys_decode_scan()` (126 host checks), target scanner in `board.c`,
  `pi32emu` `--key1/--key2` P33/GPIO model round-trips all defined key bits
  (idle 0, all-pressed `0x717FCFFF`/`0x3` → logical `0xC00FFFFF`), debounce
  and 100-scan PLED toggle verified, no traps.
- [ ] Optional debug UART/log ring; live-unit pin/polarity confirmation (no
  flash writes).
- [ ] SDK-backed drivers: triggers (ADC), sticks (UART2 hjc723), IMU (I²C),
  rumble (MCPWM), LEDs (SPI1 RGB), flash store, USB composite HID.
- [ ] Flash store integration preserving VM/BTIF/key_mac; USB composite HID;
  Bluetooth Classic HID composite (gamepad/keyboard/mouse/consumer).
- [ ] Package raw flash image / `.ufw` for the G7 Pro v2.55 layout and flash
  via `impl/flash-vm` (on-demand Alpine VM) after backup verification.

## Next milestones

1. Add optional debug UART/log ring (confirm SDK UART/overlay pins first),
   then continue with SDK-backed drivers for G7 pins from
   `include/g7_board.h`; validate each line on hardware before enabling.
2. Enable flash VM/BTIF only with the full backup verified and VM/BTIF/key_mac
   preserved; no flash writes until hardware verification is requested.
3. Implement remaining host-testable pieces (profile config engine/QMK layers,
   host config parser/CRC32 responder, stick/trigger/IMU pure logic tests).
4. When hardware is requested: confirm board map on live unit non-invasively,
   package image via verified backup/UBOOT/JLFS flow, hardware-in-loop checks.
