---
name: pico-br23-flasher
description: Use this skill whenever working with the standalone Raspberry Pi Pico / RP2040 BR23 USB_KEY recovery and UBOOT/LoaderV2 flasher in tools/pico-br23-flasher/ — building or flashing g7p_br23_flasher.uf2 via BOOTSEL / 1200-baud touch, running g7p.py or scripts/pico-flash.sh, staging br23loader.bin and g7pro-slot.bin, probing BR23 chip key / flash ID with info, capturing dual CDC0/CDC1 logs, recovering a controller stuck in Code 43 / non-responsive USB, or debugging Pico-PIO-USB host / MengLi / BOT transfers.
---

# Pico BR23 standalone USB_KEY recovery & flasher workflow

Use **`scripts/pico-flash.sh`** for all Raspberry Pi Pico flasher builds, tests,
BOOTSEL UF2 updates, non-destructive BR23 loader probes (`info`), staging, and
controller slot-B recovery flashes. Do **not** hand-roll `picotool`, inline
pyserial 1200-baud scripts, or raw `g7p.py` flags unless debugging `g7p.py`
itself.

## Quick facts

- **Pico USB device (to Mac):** `2E8A:000A` (`G7 Pro BR23 Flasher`), two CDC ACM interfaces:
  - **CDC0** (lower `/dev/cu.usbmodem*`): timestamped `dlog()` + TinyUSB host console; **1200-baud touch on CDC0** enters RP2040 BOOTSEL (`/Volumes/RPI-RP2`, `2E8A:0003`).
  - **CDC1** (higher `/dev/cu.usbmodem*`): line/binary control channel (`ping` → `PONG`, `status`, `info`, `sloader`, `simage`, `scommit`, `sflash`, `sclear`, `rekey`).
- **Pico USB-A host adapter (to G7 Pro controller):**
  - `GP0` (pin 1) → `D+`, `GP1` (pin 2) → `D-`, pin 40 `VBUS` → adapter `+5V`, pin 38 `GND` → `GND`.
  - Recovery runs on `PIO0` (`0x16EF` Polarity A, 3/30/10 µs rotation + 1 ms SOF calibration pulses); USB host runs pristine `Pico-PIO-USB 0.7.3` (1 packet/ms, 3× packet retry) on `PIO1` (`Core 1`).
- **Pinned artifacts & hashes:**
  - Stock controller full backup (`1,048,576 B`): `binaries/g7pro-official/backups/controller-v255-full-flash.bin` — sha256 `e158b1b4f264257bd62555f9d53393661d88e289457e773868d870e3f640bc16`.
  - `br23loader.bin` (`11,264 B`, CRC32 `46F061E8`): `third_party/jl-uboot-tool/data/loaderblobs/usb/br23loader.bin` — sha256 `7384429e33ee1f340fbffe46aa928a0099c163e1374a40f6f9f27468a6f16ddf`.
  - Expected controller identity: UBOOT `4c4a:2342` (`BR23` / `UBOOT1.00`), `chip_key = 0x4317`, `dev_type = 3`, `flash_id = 0xCD7114`.
  - Writable controller range (enforced in Pico C firmware): **only slot B `[0x86000, 0xFC000)`** (`118 × 4 KiB` sectors). Boot chain, VM (`0xFC000`), BTIF (`0xFE000`), and `key_mac` (`0xFF000`) are hardware-refused.

## Preflight

Run both commands first and stop on any mismatch or test failure:

```sh
scripts/pico-flash.sh status   # verify backup/loader hashes, UF2s, and live Pico state
scripts/pico-flash.sh test     # run 32 stdlib protocol/CRC/BOOTSEL/info unit tests
```

Before staging or flashing a custom controller image, **always** run the
firmware pre-flash gate too:

```sh
scripts/g7.sh preflight-flash  # host ASan tests + pi32emu normal/combo + target ELF audit + image-check
```

## Commands (use the wrapper)

| Task | Command |
|---|---|
| Preflight hashes + Pico status | `scripts/pico-flash.sh status` |
| Run host unit tests | `scripts/pico-flash.sh test` |
| Offline CMake/Ninja UF2 build | `scripts/pico-flash.sh build` |
| Update Pico UF2 via 1200-baud BOOTSEL + verify `PONG` | `scripts/pico-flash.sh bootsel` |
| Update Pico with host-only UF2 (no `USB_KEY`) | `scripts/pico-flash.sh bootsel --uf2 tools/pico-br23-flasher/build/g7p_br23_flasher_hostonly.uf2` |
| Clear `PENDING`/`FAILED` header (preserves XIP loader bytes) | `scripts/pico-flash.sh clear` |
| Stage `br23loader.bin` + `build/g7pro-slot.bin` | `scripts/pico-flash.sh stage [path/to/g7pro-slot.bin]` |
| **Non-destructive loader + chip ID smoke test** (tees CDC0) | `scripts/pico-flash.sh info` |
| **Full USB_KEY recovery + slot-B write/verify** (tees CDC0) | `scripts/pico-flash.sh flash --timeout 300` |
| Force Pico into `USB_KEY` mode without auto-flash | `scripts/pico-flash.sh rekey --watch` |

## Standard recovery & flash procedure

1. **Build & preflight both sides:**
   - `scripts/g7.sh preflight-flash` (confirms `g7pro-slot.bin` passes all boot/stack/ISP/CRC gates).
   - `scripts/pico-flash.sh test && scripts/pico-flash.sh build`.
2. **Update the Pico UF2 (if firmware changed):**
   - `scripts/pico-flash.sh bootsel` (automatically sends 1200-baud touch on CDC0, copies `g7p_br23_flasher.uf2` to `/Volumes/RPI-RP2`, and waits for `PONG`).
   - *macOS note:* If `RP2 Boot` (`2E8A:0003`) or `G7 Pro BR23 Flasher` (`2E8A:000A`) is held Unauthorized by macOS "Allow accessories to connect", ask the user once to click **Allow**.
3. **Stage & smoke-test loader upload before touching controller flash (when debugging link/protocol):**
   - `scripts/pico-flash.sh clear` (if a prior header exists), `scripts/pico-flash.sh stage`, then `scripts/pico-flash.sh clear` + `scripts/pico-flash.sh rekey` + `scripts/pico-flash.sh info`.
   - `info` loads `br23loader.bin` from Pico XIP (verified against CRC32 `46F061E8`), uploads it in 64-byte single-packet `CMD_WRITE_MEMORY` chunks to `0x12000`, jumps (`0x0001`), and verifies `key=4317 type=3 id=CD7114` **without erasing or writing any controller flash**.
4. **Auto-flash controller slot B:**
   - Ensure `PENDING` is staged (`scripts/pico-flash.sh stage`).
   - Connect the controller **only** to the Pico USB-A port via a data-capable USB-A→USB-C cable (disconnect dongle/BT).
   - Run `scripts/pico-flash.sh flash --timeout 300`.
   - When progress reaches `WAIT_KEY`, ask the user to **press the rear reset pinhole** (power off, ~1–2 s), then **short-press Home/Logo** to power on while the Pico keys `0x16EF`.
   - Observe CDC0 tee (`$TMPDIR/opencode/g7p-flash.log`) and phase transitions: `WAIT_KEY → WAIT_UBOOT → LOADER → INFO → FLASH (105/105) → RUN_APP → DONE`.

## Verification

- Report the actual `status` / `info` / `flash` output, UF2 SHA-256, `g7pro-slot.bin` SHA-256, and final `state=DONE` sector count (`105/105`).
- After `DONE`, unplug the controller from the Pico adapter, plug it into the host Mac or `cpc`, and confirm it enumerates as `3537:01ab` (G7 Pro Stage-2 CDC) rather than Code 43.

## Safety rules (do not skip)

- Never pass `--no-backup-check` against real hardware; `controller-v255-full-flash.bin` (`e158b1b4…bc16`) must verify first.
- Never widen `JL_WRITE_MIN` (`0x86000`) or `JL_WRITE_END` (`0xFC000`) in `jieli_uboot.h`.
- Always leave CDC0 console capture enabled (`scripts/pico-flash.sh` does this automatically) so USB/BOT errors are visible on the first try instead of requiring blind re-runs.

## References

- `AGENTS.md` — hard workspace invariants and pre-flash gate
- `notes/10-sdk-and-uboot-reference.md` — BR23 ROM UBOOT / LoaderV2 / MengLi / Pico-PIO-USB protocol & timing reference
- `notes/05-hardware-update-path-and-backup.md` — hardware wiring and bring-up history
- `tools/pico-br23-flasher/README.md` — hardware pinout and architecture
