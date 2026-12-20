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
- Official recovery/update mode: hold **Xbox/Logo + Menu** while plugging
  USB-C → USB `4c4a:2342` "BR23 UBOOT1.00" mass storage.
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
| Emulator smoke assertions | `scripts/g7.sh emu-test` (= `make -C impl/g7pro-fw emu-test`, uses patched `cache/pi32emu-src/target/release/pi32emu`) |
| Full BT stack link check | `scripts/g7.sh bt-link-check` (= `make -C impl/g7pro-fw bt-link-check`) |
| Cross-build ELF + raw bin | `scripts/g7.sh build` |
| Pack slot-B flash image | `scripts/g7.sh pack` → `build/g7pro-flash.bin` (1 MiB) + `build/g7pro-slot.bin` (write at SPI `0x86000`) |
| Offline packer check | `scripts/g7.sh image-check` (stock verify + byte-identical roundtrip + pack + verify) |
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

- Put controller in UBOOT mode: unplug USB-C, hold **Xbox + Menu**, plug USB-C
  while holding, wait ~3 s. Verify on host: device `4c4a:2342`, "BR23
  UBOOT1.00".
- Mac: `scripts/g7.sh vm-dump <out.bin>` runs `jl-uboot-tool` in the on-demand
  Alpine VM and writes the file back to the host; `scripts/g7.sh vm-reset`
  boots it back; `scripts/g7.sh vm-write <image.bin> [addr]` writes.
- Installer/wrapper details: `impl/flash-vm/README.md`, `impl/flash-vm/flash.sh`.
- If the Mac/VM can't claim the USB mass-storage device, use `cpc` (Windows)
  via T3 Code's `cpc` environment (`delegate_task` with `target.environmentId`
  = `9fcc5c08-780f-4a6e-8daf-289bc1d5a7d8`); `jl-uboot-tool` is staged at
  `C:\Users\chris\AppData\Local\Temp\jl-uboot-tool\`. Avoid raw ssh unless the
  environment is unavailable.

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

- `impl/g7pro-fw/` — firmware skeleton: `Makefile`, `src/core/g7_input.c` (host
  testable), `src/hal_stub.c`, `src/startup.S`, `ld/br23-g7pro.ld`,
  `tests/test_input.c`.
- `impl/flash-vm/` — on-demand Alpine ARM64 VM scripts + `flash.sh`.
- `scripts/setup-env.sh`, `scripts/env.sh`, `scripts/g7.sh` — environment +
  stable entrypoint.
- `notes/00-overview.md`, `notes/04-custom-firmware-path.md`,
  `notes/05-hardware-update-path-and-backup.md`,
  `notes/06-macos-toolchain-and-env.md` — project findings/decisions.
- References (gitignored): `third_party/fw-AC63_BT_SDK/`,
  `third_party/c2-open-firmware/` (Apache-2.0 BR23 custom firmware),
  `third_party/chitu-pro2-cfw/` (GPL BR23 firmware with native macOS build),
  `third_party/pi32v2-toolchain-macos/`, `third_party/jl-uboot-tool/`.

## Expectations for an agent

- Run the commands, don't just describe them; report actual output/sha256s.
- Keep changes small and testable; add a host test for any new core logic.
- Explain deviations from this skill rather than silently inventing a new
  build/flash path; update this skill/notes when the process changes.
