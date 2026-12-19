# Path to custom / QMK-level on-device firmware

## Why this is plausible

- Both controller and dongle are JieLi **AC695X/BR23** (`pi32v2`), the same
  family as the GameSir Cyclone 2, for which `muhchaudhary/c2-open-firmware`
  built a complete replacement firmware on the public JieLi SDK
  (`Jieli-Tech/fw-AC63_BT_SDK`, Apache-2.0): Bluetooth Classic HID reports
  (SInput/DS4/Switch/Xbox BT), USB XInput, config protocol, LED/rumble/power
  drivers, flashing and rollback.
- Stock G7 Pro firmware itself was built from the SDK's
  `apps/dongle/board/br23/board_ac695x_demo.c` (build-path string in both
  app.bin files), so the CPU/OS/BT/HID stack is the same SDK.
- Stock controller already carries composite HID descriptors with keyboard
  (report 0x03), mouse (report 0x09), consumer (0x02) and gamepad (0x01)
  collections, proving the BT stack can expose them without drivers on
  Windows/macOS. What's missing in stock is arbitrary programmable logic.

## Tools needed

1. **Toolchain / SDK**
   - JieLi Linux toolchain: `c2-open-firmware/fw-re/get-toolchain.sh`
     (clang 4.0.1 + pi32v2 binutils `objdump --triple=pi32v2`, pinned
     version 20260730.1).
   - `Jieli-Tech/fw-AC63_BT_SDK` pinned commit from
     `c2-open-firmware/firmware/sdk/SDK_COMMIT`; `firmware/build.sh`,
     `firmware/mkimage.py`, `patch_sdk.py` show how to package a flash image.
2. **Disassembly / naming**
   - `probes/jl_flash.py` → app.bin (done).
   - Build an ELF from app.bin with `mkelf.py app.bin app.elf 0x1E000C0`;
     disassemble with JieLi objdump. `c2-open-firmware/fw-re/sdk/sdkmatch.py`
     can name hundreds of SDK functions by matching a built SDK.
   - Ghidra pi32v2 processor module (available from community; see
     c2-open-firmware docs).
3. **Flashing / backup**
   - GameSir family config command `0F 17 55 88` enters BR23 UBOOT on some
     GameSir pads; verify on G7 Pro (protocol docs say 109b/109c/etc. answer
     vendor commands; 6701 "HID game mode" should be exited first, e.g. via
     config identity or SHARE+MENU/cable).
   - BR23 loader blob already available from dongle firmware
     (`extracted/dongle-v157/05_br23loader.bin`); `kagaimiq/jl-uboot-tool`
     and OpenSir rescue can read/write full flash via USB mass-storage in
     Mask-ROM (`4c4a:2342` "BR23UBOOT1.00").
   - Recovery if firmware is broken: USB_KEY hardware tool (RP2040/Arduino)
     + manual reset; see kagaimiq/jielie issue #14 and c2-open-firmware
     `tools/usbkey-mega2560/`.

## Safety / risk

- **Back up before writing**: full 1 MB controller flash (includes
  calibration, VM, BTIF pairing and `key_mac`) and dongle flash (512 KB).
  Do not overwrite `0xFC000+` on controller without understanding
  calibration/BT storage.
- Never flash controller `.ufw` into the dongle or vice versa; they are
  distinct images with different flash sizes/partitioning.
- Controller has TRIPLE_UBOOT=YES; keep validated backup and test loader
  entry before writing.
- Hardware may be openable only by opening shell (no external serial);
  backup over USB is the safe route.

## Hardware porting work (for full custom firmware)

`c2-open-firmware` gives drivers/protocols for Cyclone 2; G7 Pro board
(`SL-3103A-main-V1.22`) differs at least in:
- buttons/paddles (L4/R4/L5/R5 + M + Share; 20+ buttons),
- TMR/Hall sticks and Hall triggers (ADC/pins, calibration),
- IMU QMI8658 (same driver exists),
- rumble motors, LEDs, charging/dock,
- 2.4 GHz link pairing/identity if stock dongle must keep working.

Need pin mapping from stock disassembly (`pinscan.py`, `sfrscan.py`,
`callsites.py` in c2-open-firmware) and/or board photos. A first custom
firmware can focus on: boot, read buttons/sticks/triggers, Bluetooth Classic
HID composite (gamepad + keyboard + mouse), QMK-like layer/macro engine, config
over USB for remapping; later add rumble/IMU/LEDs/dock/dongle link.

## Alternatives if on-device full rewrite stalls

1. **Stock remap engine only** — configure keyboard/mouse/gamepad bindings
   via Nexus/OpenSir/g7ctl; works now, zero firmware risk, but limited to
   fixed remap table/macros (no layers/combos/arbitrary logic).
2. **Intermediary dongle** (RP2040/RPi/8BitDo adapter-like): read controller
   BT/USB HID and re-emit as standard keyboard/mouse/gamepad; accepts
   sacrifice #1; off-device HID host stack can be QMK/ZMK-like.
3. **Host software** (custom driver/daemon): easiest, lowest priority per user.

## Immediate next steps

1. Confirm live controller firmware (query `0x09`) and test switching out of
   6701 to config identity; does not require writing.
2. Full USB flash dump of controller + dongle (and store backups outside git).
3. Get/generate board pinmap: photograph PCB, identify MCU (XC1/BP2M514) and
   8-pin chip; try existing JieLi `pinscan`/strings to derive stock mappings.
4. Set up JieLi toolchain + SDK build, reproduce `c2-open-firmware` build for
   reference, then create G7 Pro board target.
5. Prototype QMK-like logic on top of a custom BT HID firmware and flash only
   after recovery path verified.
