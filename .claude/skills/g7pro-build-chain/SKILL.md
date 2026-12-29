---
name: g7pro-build-chain
description: Use this skill whenever working on the GameSir G7 Pro / JieLi AC695X BR23 controller or dongle firmware project in /Users/christian/re — building or testing custom firmware, running host tests, cross-compiling with pi32v2-clang/ld.lld, disassembling or emulating with pi32d/pi32emu/pi32fw, analyzing stock v2.55 controller or v1.57 dongle images, packaging `.ufw`/flash images, or dumping/flashing via BR23 UBOOT (Alpine flash VM or cpc). Also use when the user mentions pi32v2, BR23, AC695X, jl-uboot-tool, GameSir G7 Pro firmware, or the flash VM.
---

# GameSir G7 Pro build chain

Use this skill for any build, test, emulation, disassembly, or flashing work in
this repo. Prefer the wrapper scripts below over ad-hoc commands so results are
consistent and safe.

## Target facts (quick reference)

- Controller: GameSir G7 Pro, MCU **JieLi AC695X / BR23 / pi32v2**, 1 MiB SPI NOR,
  chip key `0x4317`, XIP entry `0x01E000C0`.
- Live stock firmware: controller **2.55** (`JS_3103_DV`), dongle **1.57**
  (`JS_3103_DG`).
- Stock firmware images: `binaries/g7pro-official/extracted/controller-v255/`
  and `dongle-v157/` (gitignored; re-extract with probes if missing).
- **Full backup (never lose it):**
  `binaries/g7pro-official/backups/controller-v255-full-flash.bin`
  sha256 `e158b1b4f264257bd62555f9d53393661d88e289457e773868d870e3f640bc16`.
- Official recovery/update mode (UBOOT): the G7 Pro is battery-powered, so
  unplugging USB-C does **not** reset it. Power it off (rear pinhole), then hold
  **Xbox/Logo + Menu** while powering on → USB `4c4a:2342` "BR23 UBOOT1.00".
  On our firmware, CDC `boot` (what `dev-cycle` uses) is the normal route.
- Active slot B layout: dirhead `0x86000` (ENC `0xFFFF`), `app_area_head`
  `0x86020` (SFC key `0x4317`, stream `0x68797` B through `0xee7b6`),
  `app.bin` at `0x860e0` / offset `0xC0` (XIP `0x1E000C0`), stock app
  391,684 B; `cfg_tool.bin` at `0xe5ae4`; chained `tone` area at
  `0xe5e68` and `eq_cfg_hw.bin` at `0xee5d8` preserved by the packer.

## Preflight

In a fresh shell, run once:

```sh
scripts/setup-env.sh       # idempotent; installs toolchain/compiler/SDK/refs if missing
source scripts/env.sh      # puts pi32d/pi32emu/pi32fw and pi32v2-clang on PATH
scripts/g7.sh status       # verify paths, tools and backup hash
```

If `scripts/setup-env.sh` reports missing modules or the VM isn't built, run
`scripts/g7.sh vm-build` once (downloads pinned Alpine image, ~217 MB).

## Core commands

| Task | Command |
|---|---|
| Host unit tests (ASan/UBSan) | `scripts/g7.sh test` |
| Emulator smoke + ELF safety assertions | `scripts/g7.sh emu-test` (= `make -C impl/g7pro-fw emu-test`, uses patched `cache/pi32emu-src/target/release/pi32emu`) |
| **Full pre-flash safety gate** | `scripts/g7.sh preflight-flash` (`test` + `emu-test` + `g7pro.elf` stack/SRAM/noinit audit + `image-check`) |
| Full BT stack link check | `scripts/g7.sh bt-link-check` (= `make -C impl/g7pro-fw bt-link-check`) |
| Cross-build ELF + raw bin | `scripts/g7.sh build` |
| Pack slot-B flash image (runs pre-flash gate) | `scripts/g7.sh pack` → `build/g7pro-flash.bin` (1 MiB) + `build/g7pro-slot.bin` (write at SPI `0x86000`) |
| Offline packer check | `scripts/g7.sh image-check` (stock verify + byte-identical roundtrip + pack + verify) |
| Open G7 Browser Workbench (WebHID + WebSerial) | `scripts/g7.sh ui` (serves `tools/g7-workbench/index.html` on `http://127.0.0.1:8765` and opens Chrome) |
| **Visual operator input prompt** (buttons / sticks / triggers) | `scripts/g7.sh ui-prompt "rotate the sticks twice then A and then B"` (opens workbench with step-by-step guided HUD & live verification; see `notes/12-ui-ux-workbench-spec.md`) |
| Disassemble/stats raw firmware | `scripts/g7.sh disasm [file]` |
| Run pi32v2 emulator | `scripts/g7.sh emu impl/g7pro-fw/build/g7pro.elf --steps 100 --regs` |
| Raw compiler flags | `-target pi32v2 -mcpu=r3 -Os -flto` + `pi32v2-ld.lld -T ld/br23-g7pro.ld` |
| Reference toolchain verify | `third_party/pi32v2-toolchain-macos/pi32v2ctl verify` |

Workflow for firmware changes:

1. Put hardware-independent logic under `impl/g7pro-fw/src/core/` behind
   `include/g7_hal.h`; add/extend tests in `impl/g7pro-fw/tests/`.
2. `scripts/g7.sh test` — must pass before cross-building.
3. `scripts/g7.sh build` — creates `impl/g7pro-fw/build/g7pro.elf` and `.bin`.
4. Optionally run `scripts/g7.sh emu ...` or `scripts/g7.sh disasm ...`.
5. Record confirmed findings in `notes/*.md` and update `HYPOTHESES.csv`.
6. Commit changes to the workspace repo `christian-ehrisman/gamesir-g7pro-re`
   (firmware/backup binaries are gitignored; keep only notes/code/scripts).

## Flashing / dumping over BR23 UBOOT

Only when the controller is wired via USB-C, **not** through the dongle.

- Put controller in UBOOT mode: on our firmware send CDC `boot` (or let
  `dev-cycle` do it). Otherwise power it off with the rear pinhole, hold
  **Xbox/Logo + Menu** and power on. Verify on host: device `4c4a:2342`,
  "BR23 UBOOT1.00".
- Mac: `scripts/g7.sh vm-dump <out.bin>` runs `jl-uboot-tool` in the on-demand
  Alpine VM and writes the file back to the host; `scripts/g7.sh vm-reset`
  boots it back; `scripts/g7.sh vm-write <image.bin> [addr]` writes.
- Installer/wrapper details: `impl/flash-vm/README.md`, `impl/flash-vm/flash.sh`.
- If the Mac/VM can't claim the USB mass-storage device, use `cpc` (Windows)
  via T3 Code's `cpc` environment (`delegate_task` with `target.environmentId`
  = `9fcc5c08-780f-4a6e-8daf-289bc1d5a7d8`); `jl-uboot-tool` is staged at
  `C:\Users\chris\AppData\Local\Temp\jl-uboot-tool\`. Avoid raw ssh unless the
  environment is unavailable.

### Default iterate loop: `scripts/g7.sh dev-cycle` (Mac-only, no Pico)

Validated 2026-12-21. Controller on the Mac running our firmware (`/dev/cu.usbmodemG7PRO*`):

```sh
scripts/g7.sh dev-cycle --cmd btstart --cmd bt --seconds 10   # build+flash+run
scripts/g7.sh dev-cycle --no-flash --cmd bt                   # just re-read log / commands
```

It runs `preflight-flash` -> CDC `boot` -> UBOOT `4c4a:2342` ->
`impl/flash-vm/flash.sh write-verify` (refuses anything outside slot B
`[0x86000,0xFC000)` or unaligned, checks the stock backup sha256, then a full
1 MiB read-back: boot chain/VM/BTIF/key_mac must equal stock, slot B must equal
the image) -> the controller resets into firmware by itself -> boot log + CDC
commands -> `$TMPDIR/opencode/g7-dev-<ts>.log` (+ `-readback.bin`). Cycle ≈ 70 s.
Exit 5 = controller is neither in firmware nor UBOOT: only then ask the user for
rear pinhole + Home/Logo. Use the Pico (`pico-br23-flasher`) only if dev-cycle fails.

Build switch `G7_WIRED_HID` (notes/24; default 0 until the wired gamepad is verified live):
1 = the wired gamepad (HID + CDC in the middle position, changes the USB bring-up: first
flash only after Pico `info`), 0 = the CDC-only USB exactly as before it.

### EEPROM write rule

- 24C64 backup: `binaries/g7pro-official/backups/controller-eeprom-24c64-20261221.bin`
  (sha256 `afc0314d…5f3d`). Writes only to `0x0C00–0x15FF` + `0x1C00–0x1EFF` (config blob, `g7_eemap.h`) and `0x1F00–0x1FFF` through `g7_eeprom_write_page()`
  (page-bounded, ACK-polled, read-back verified, app_core context only). CDC `eewguard` must
  print PASS on new images that touch the driver. Re-dump (`eedump` 128-byte chunks, retry
  per chunk) and diff against the backup after any change to the write path.

## Recovery path (change with care; no user approval needed)

The user has delegated firmware decisions (2026-12-24): change, flash and test on
your own judgement, also unattended; ask only for physical actions or preferences.
Early boot is what makes `dev-cycle` work; keep it boring and change it only when
the change is the fix, one change at a time, after `preflight-flash` passes and an
independent recovery route (Pico `info`, power-on Xbox+Menu UBOOT) is confirmed;
verify CDC `boot` live right after flashing.  It covers:
`startup.S`, `crt_init.c`, `g7_guard_boot()`/`g7_setup_arch()` guard + clocks,
USB/CDC bring-up (`g7_usb_start`, `g7_log_init`, CDC console), the CDC `boot`
command / `g7_request_isp()`, the Home+Options combo, and the always-on 4 s
watchdog (`wdt_init` at the end of `g7_setup_arch`, fed only by `g7_wdt_kick()`
from the app_core loop / btstart trace points; SDK `wdt_clear` from the idle task
is wrapped to a no-op). Put Bluetooth/SDK experiments **only behind `btstart`**
(or another explicit CDC command), never on the boot path. `wdtest irq|block`
self-tests the watchdog (both reset with `rst_src=0x4` and come back to firmware).

### Two-slot update from the running firmware (no UBOOT, notes/27)

- `scripts/g7-ota.py status | send build/g7pro-slot.bin | commit | rd ADDR LEN` writes the
  inactive slot over the CDC console (~2 min), verifies it, and installs only after the user
  holds View+Menu 2 s (`commit` keeps the window open up to 5 min; announce it first).
- dev-cycle works whichever slot is live: it writes B and zeroes A's header sector.
- Chrome/Edge (no scripts): workbench (`scripts/g7.sh ui`) → Firmware → Use the latest build /
  Choose file → Install → user holds View+Menu. Host code `tools/g7-workbench/g7ota.js`, tests
  `node tools/g7-workbench/test-ota.js [--live [--send]]`; keep it in step with `g7-ota.py`.
- Code that runs in `.ram_code` must never reference XIP flash (`0x01E0xxxx`): with the SFC
  suspended it stalls the CPU until the watchdog. `elf-safety-check` enforces this.

### Safety rules (do not skip)

- Always confirm the backup exists and hashes to `e158b1b4…bc16` before any
  write; re-dump if unsure.
- Never write without confirming the target header (`JS_3103_DV`, v2.55) and
  correct offset/layout; never cross-flash controller firmware onto the dongle
  (`JS_3103_DG`, 512 KB config) or vice versa.
- Don't touch `uboot.boot`, `key_mac`, VM/BTIF/calibration regions unless the
  change specifically requires it. Keep a recovery path (UBOOT button combo;
  `jl-uboot-tool reset`).
- Prefer read/verify first; keep stock backup outside git.

## Layout / references

- `impl/g7pro-fw/` — controller firmware (`Makefile`, `ld/br23-g7pro.ld`):
  - `src/core/` — host-testable logic behind `include/g7_hal.h` (input, keys,
    remap/config engine + macro player `g7_remap.c`, legacy engine
    `g7_engine.c`, HID, host select, gyro, stick, trigger, LED, power, rumble,
    mode, EEPROM map/records);
  - `src/target/` — BR23 board code (`startup.S`, `crt_init.c`, `app_main.c`,
    ADC/I²C/EEPROM, CDC console `g7_cfg_target.c`/`g7_log.c`, SDK glue/wraps);
  - `src/sdk_bt/`, `src/sdk_usb/` — JieLi SDK BT (EDR HID) and USB (CDC/HID) glue;
  - `tests/test_*.c` — host tests (`scripts/g7.sh test`);
  - `tools/cfgsim.c` (config simulator used by `g7-config`), `tools/g7image.py`
    (packer), `tools/emu_smoke.py`.
- `impl/g7pro-dongle/` — custom dongle firmware (XInput receiver). **Its own hard
  rules are in `notes/25-custom-dongle.md`** (never `pico-flash.sh stage/flash`
  or `flash-vm write` on the dongle, never put it in its bootloader on the Mac,
  VM/BTIF `0x7D000–0x7EFFF` off limits; reflash only with `./dg.py write`).
- `tools/g7-config/` — plain-language config tool (skill `g7-config`);
  `tools/g7-workbench/` — browser workbench (`scripts/g7.sh ui`; re-run
  `scripts/g7-ui-cpc.sh` after changes); `tools/pico-br23-flasher/` — Pico
  recovery flasher (skill `pico-br23-flasher`).
- `impl/flash-vm/` — on-demand Alpine ARM64 VM scripts + `flash.sh`.
- `scripts/setup-env.sh`, `scripts/env.sh`, `scripts/g7.sh` — environment +
  stable entrypoint.
- If the controller cannot enter UBOOT via buttons/CDC (e.g. stuck in Code 43),
  load skill **`pico-br23-flasher`** and use **`scripts/pico-flash.sh`** (`info`
  then `flash`) with the Raspberry Pi Pico `USB_KEY` (`0x16EF`) adapter.
- `notes/00-overview.md`, `notes/04-custom-firmware-path.md`,
  `notes/05-hardware-update-path-and-backup.md`,
  `notes/06-macos-toolchain-and-env.md`,
  `notes/10-sdk-and-uboot-reference.md` — project findings, SDK/UBOOT reference & invariants.
  `notes/00-overview.md` has the current status and an index of all notes.
- References (gitignored): `third_party/fw-AC63_BT_SDK/`,
  `third_party/c2-open-firmware/` (Apache-2.0 BR23 custom firmware),
  `third_party/chitu-pro2-cfw/` (GPL BR23 firmware with native macOS build),
  `third_party/pi32v2-toolchain-macos/`, `third_party/jl-uboot-tool/`.

## Expectations for an agent

- Run the commands, don't just describe them; report actual output/sha256s.
- Keep changes small and testable; add a host test for any new core logic.
- Explain deviations from this skill rather than silently inventing a new
  build/flash path; update this skill/notes when the process changes.
