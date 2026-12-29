# 27 — Two-slot firmware update from the running firmware

Goal: install firmware from a web page (Chrome/Edge Web Serial, e.g. a hosted workbench), like an
ESP32 web flasher. The stock update mode (BR23 UBOOT, `4c4a:2342`) is a USB mass-storage device
driven by vendor SCSI commands. Chrome blocks web pages from mass-storage devices and Web Serial does
not see it, so the running firmware receives the image over its CDC console instead and writes it
into the *other* app slot. User decision 2026-12-29: two-slot version.

Code: `include/g7_ota.h`, `src/core/g7_ota.c` (host-tested, `tests/test_ota.c`),
`src/target/g7_ota_target.c` (console + SDK flash calls), host tool `scripts/g7-ota.py`.

## Flash layout facts used

- JLFS header at `0x10000` lists two `app_dir_head` slots: **A** header `0x11000` (area `0x11020`),
  **B** header `0x86000` (area `0x86020`). Stock v2.55 runs B; A's first 40 bytes are zero (stock's
  own updater went A→B and zeroed A).
- Slot = 32-byte header (ENC key `0xFFFF`) + SFC stream. Decoded header: `u16 hcrc` (crc16 of
  bytes 2..31), `u16 dcrc` (plain stream), `u16 enc_crc` (stored stream), **`u16 version`**,
  `u32 size`, flags/resvd `FF FF`, idx `FFFF`, name 16 × `FF`. g7image.py used to read
  enc_crc+version as one u32 `off`; it now masks the version (stock B: version 0, enc_crc `bdef`).
- The SFC cipher's block key is `key ^ ((pos - area_start) >> 2)`: relative to the slot, so the same
  stream bytes are valid in either slot. App code is linked at XIP `0x1E000C0`, mapped from whichever
  slot UBOOT picked (`boot_info_get_sfc_base_addr()` = running area).

## What the SDK's dual-bank updater does (cpu/br23/liba/update.a, LLVM bitcode → `llvm-dis`)

- `update_target_update_info_get`: target = the slot not running (`get_current_run_code_index`).
- Writes the target area sector by sector, verifies, then `flash_update_set_info_handle`: reads the
  running header, **new header version = running version + 1**, enc_crc = new crc, length = size,
  header crc redone, ENC-encoded, `sfc_write(target - 32, 32)`. It does not clear the old header, so
  UBOOT must pick the higher version when both are valid.
- `flash_update_clr_boot_info(RUNNING|UPDATE)` erases the 4 KiB sector holding that slot's header
  ("system will run the other bank if available").

We write the header last with version + 1 **and** zero the running header (bits only cleared, no
erase), like stock did to A. At every step at least one valid slot exists; afterwards exactly one.

## SDK flash routines (cpu.a vm.c, bitcode)

- `norflash_erase(200, addr)` (4 KiB, cmd `0x20`), `_norflash_write` (page program `0x02`),
  `_norflash_read`, `spi_*`, `enter/exit_spi_code`, `exit/enter_continue_mode` are all in
  `.volatile_ram_code` (our linker script puts it in RAM). `enter_spi_code` disables IRQs and calls
  `sfc_suspend(1)`; `exit_spi_code` calls MaskROM `sfc_resume` (`0x021127d8`; the libc_shim no-op is
  emu-only).
- `norflash_write` needs the mutex and `flash_info.capacity` (refuses past it): `norflash_open` →
  `norflash_init` (mutex, CS variant from `0x1E521C` bit 5, SFR set-up as stock boot) and
  `norflash_ioctl(103)` → `read_flash_id` (capacity). `read_flash_id` also calls
  `norflash_set_write_protect(1)`, which reads a wp table at capacity−44 (key_mac area, all `FF` on
  this unit → length check fails → no status-register write).
- `sdfile_check_write_protect` checks a static table filled by `sdfile_init` (which we skip): all
  zero → nothing protected.
- **RAM code must not touch XIP flash.** Between `enter_spi_code` and `exit_spi_code` flash is not
  memory-mapped; any instruction fetch or data load from `0x01E0xxxx` stalls the CPU until the 4 s
  watchdog (`rst_src=0x4`, `crash: none`). Our LTO run turned the `switch` in `spi_read_dma` /
  `spi_write_dma` (SFC read mode → SPI0 width bits) into a 16 × u16 lookup table in
  `.rodata.cst32`, and our `.text` rule `*(.rodata*)` claimed it before the `.data` rule
  `*(.rodata.cst*)`: every `ota status` wedged (HYPOTHESES #34–#36; found with `.g7_noinit`
  breadcrumbs). Fix: `.text` no longer matches `.rodata.cst*` (all four pools, 0xEC bytes, now in
  `.data`). `elf-safety-check` (pre-flash gate) now fails if any `.ram_code` function names an XIP
  address (allowlist with reasons in `tools/emu_smoke.py`).
- `sfc_norflash_mutex` is recursive (`norflash_ioctl` holds it while `read_flash_id` →
  `update_norflash_write_protect` pends it again; works live).
- The firmware's FLASH_WRITE traps (`sdk_wraps.c`) stay for every SDK caller (`sfc_write`,
  `norflash_ioctl` erase). `g7_ota_target.c` calls `__real_norflash_erase` / `__real_norflash_write`
  directly (checked in the disassembly: `hal_erase`→`norflash_erase`, `hal_program`→`norflash_write`,
  `sfc_write`→`__wrap_norflash_write`).

## Protocol (CDC console, hex numbers, replies `ota: …`)

```
ota status                     running slot, both headers (valid/version/size)
ota begin <total> <crc32>      target = other slot; total = 32 + stream ≤ 0x75000
ota w <off> <len> <crc32>      one 4 KiB sector (last may be shorter) -> "ota: d 0", then
ota d <base64>                 ≤ 56 chars (42 bytes) per line -> "ota: d <bytes so far>";
                               the last line -> "ota: w <off> ok" after erase + program
                               + read-back (or "ota: w <off> ERR …"; the host resends)
ota end                        image crc32, header, size, stored-stream crc16 read back from flash
                               -> "ota: end ok verified … (<ms>)"; ~6.5 s for a 428 KB image
ota commit                     30 s window: hold View+Menu 2 s on the controller ->
                               header (version+1) written, running header zeroed, reboot
ota abort | ota rd <addr> <len>
```

**CDC receive limits (measured 2026-12-29), why the host does stop-and-wait:** the console reads
the OUT endpoint with the SDK's `cdc_read_data` (double-buffered endpoint, `usb_g_ep_read`, len 64).
Streaming lines back to back, and any packet that follows a full 64-byte packet, jams it:
`usbdiag` kind 3, `rxcsr=0003` (RxPktRdy + FIFOFull), `rxcount=0`, until the console's jam healer
drops a packet 1.5–2 s later (data lost). So every line stays < 64 bytes, and the host sends the
next line only after the device's ack: one packet in flight. Measured: 428 KB in ~2 min (~3.5 KiB/s),
no resends. The console/USB code (recovery path) is unchanged.

**Watchdog:** all OTA work runs in the log task (prio 5) and app_core alone feeds the 4 s watchdog;
`hal_read` yields a tick every 50 ms (`OTA_YIELD_MS`). Without it `ota end` (6.5 s) reset the
controller.

Guards: the core only erases/programs inside the target slot (`g7_ota_range_ok`); the target HAL
re-checks every address and allows the running slot only for the 32-byte all-zero header write
during commit. Boot chain `[0, 0x11000)`, VM/BTIF/key_mac `[0xFC000, …)` are unreachable.

## Mac flashing path with two slots

`flash.sh write-verify <slot> 0x86000` (dev-cycle) writes B, then zeroes slot A's first sector
`[0x11000, 0x12000)`, so B is the only bootable slot whatever an update left in A. Read-back:
boot chain `[0, 0x11000)` == stock, slot == image, A sector zeroed, VM/BTIF/key_mac == stock.
Live 2026-12-29: works (`readback slot A hdr [0x11000,0x12000) zeroed (inactive)`, READBACK VERIFY
OK) on every dev-cycle.

## Live results (2026-12-29)

- SDK flash path inside our firmware: id `cd7114`, capacity `0x100000`; raw reads match the backup
  (JLFS header `0x10000`) and the written image — after the `.rodata.cst*` fix (#34–#36).
- `g7-ota.py send build/g7pro-slot.bin`: 428 KB into slot A in ~2 min, no resends; `ota end` 6.5 s;
  host spot reads of A (start, middle, end) match the image.
- `g7-ota.py commit` + View+Menu 2 s: `commit ok slot=11000 version=1`; the controller restarted
  from **slot A, version 1** (B header zeroed), console and keys normal (#37: UBOOT boots the valid
  slot; the slot-relative cipher means one image runs from either slot).
- dev-cycle from the slot-A firmware: CDC `boot` → UBOOT → B written, A zeroed, READBACK VERIFY OK,
  B running again. The Mac path works whichever slot is live.
- Missed confirm windows change nothing (state stays VERIFIED); `g7-ota.py commit` re-arms the
  firmware's 30 s window for up to 5 min (`--wait`).

## Web flasher (workbench Firmware page, 2026-12-29)

- `tools/g7-workbench/g7ota.js` (UMD: `window.G7Ota` / `module.exports`) is the one copy of the
  host side for the browser: crc16/crc32, header parse, `checkImage` (header, size, stream crc16
  == enc_crc, ≤ 0x75000), `status` (+ `preflight`: answered, OTA support, flash id `cd7114`),
  `writeImage` (abort → begin → stop-and-wait sectors, 3 tries each, → `ota end`), `commit`
  (re-arms the 30 s window up to 5 min). Same rules as `g7-ota.py`: lines < 64 B, `\n` only, one
  in flight.
- `ota status` now always prints `ota: flash id=<id> capacity=<cap>` (cached after the first
  call), so the page refuses anything that is not the controller.
- Page (`index.html`, rail "Firmware"): slot table, "Use the latest build" (the UI server maps
  `/g7pro-slot.bin` to `impl/g7pro-fw/build/`, server version `X-G7-Track: 3`) or Choose file,
  Install with progress/time left, Cancel, the View+Menu callout, then reopens the port after
  the restart (`navigator.serial.getPorts()`, permission kept) and shows the new running slot.
  While it runs, `otaBusy` holds back every other console write (`imu mon` renewals, settings,
  buttons) and the `ota: d` acks stay out of the file log.
- Tests: `node tools/g7-workbench/test-ota.js` (offline: check values, stock slot B header,
  build image, refused files, a mock firmware with lost/corrupted lines, cancel, commit re-arm);
  `--live` = `ota status` on `/dev/cu.usbmodemG7PRO*`; `--live --send [file]` = write + verify
  the spare slot without commit. Node gotcha: running `stty` with the port fd as stdin clears
  O_NONBLOCK on it (shared file status) and the read poll blocks: use `stty -f <path>`.
- Live 2026-12-29 (node, same code as the page): status OK; 428 KB into slot A, 3.5 KiB/s,
  128 s, `ota end` verified, not committed.
- Live 2026-12-29 in Chrome (user click-through, "Use the latest build"): 105 sectors with no
  resends or errors, sent + verified in 125 s (`ota end` 6.7 s); View+Menu held ~5 s after the
  callout → `commit ok slot=11000 version=1`; the page reopened the port by itself ~3.5 s after
  the restart and showed "Done. The controller now runs copy A, version 1." (slot B header
  zeroed). The next dev-cycle puts B back as usual.
