# Attribution and provenance

This directory is an adaptation of **FM-1 Transporter**:

- Project: `kurogedelic/FM-1-transporter`
- License: MIT License, Copyright (c) 2026 kurogedelic
- The upstream license text is preserved in [`../LICENSE`](../LICENSE).

Files adapted from the FM-1 Transporter architecture include the PIO USB_KEY
program (`pio/usb_key.pio`), the Pico-PIO-USB bulk multi-transaction patch
(`lib/pico-pio-usb-bulk-multi-xact.patch`), the core0/core1 CDC + PIO recovery
/ BOT host layout (`src/recovery.c`, `src/pio_host.c`,
`src/transporter_proto.c`, `src/jieli_uboot.c`, `src/log.c`,
`src/usb_device.c`), and the build scaffolding.

Changes for the GameSir G7 Pro / JieLi BR23:

- BR23 UBOOT identity (`4c4a:2342`, INQUIRY `BR23` / `UBOOT1.00`) and
  BR23 LoaderV2 subset: raw 512-byte ROM loader upload at `0x12000` /
  arg `0x0001`, 256-byte loader I/O, key/device/flash-ID verification,
  slot-B-only write window `[0x86000, 0xFC000)`, per-sector read-back verify,
  `RUN_APP`.
- On-board Pico flash storage (`src/storage_layout.h`, `src/g7p_storage.c`,
  `src/g7p_flash.c`) with CRC-covered header, core0/core1 protocol commands,
  and standalone auto-flash state machine.
- Recovery changes: host-first detection, forced-rekey wait for `D+` low,
  data-line-low ACK only, PIO divider derived from 120 MHz `clk_sys`, 3/30/10
  us timing rotation with console lock keys and 24-packet bursts.
- Host changes: BR23-only descriptor/INQUIRY matching, probe retries, rekey on
  wrong device/no mount, removal of FM-1-specific softkey/MIDI paths.
- `src/newlib_lock.c`: clean-room newlib retargetable locks over Pico SDK
  mutexes (the bundled ARM GCC disables newlib's built-in lock stubs).
- `tools/g7p.py` and `tests/test_g7p_protocol.py`: G7 Pro host tool and
  protocol/header/CRC tests written for this project.

Protocol reference (used for cross-checking, not copied as source):

- `kagaimiq/jl-uboot-tool` (`jltech/uboot.py`, `cipher.py`, `crc.py`,
  `data/chips.yaml`, `data/usb-loaders.yaml`, `br23loader.bin`), staged under
  gitignored `third_party/`.

Standard dependencies remain under their own licenses: Raspberry Pi Pico SDK
(BSD-3-Clause), TinyUSB (MIT), and Pico-PIO-USB 0.7.3 (MIT).
