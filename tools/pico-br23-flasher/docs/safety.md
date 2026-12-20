# Safety limits, storage layout, and expected hashes

## Hard invariants

- Never write controller flash without a verified full stock backup.
- Never cross-flash controller and dongle firmware.
- Preserve the boot chain, VM, BTIF, and key_mac partitions.
- Controller writes are allowed only inside slot B application area
  `[0x86000, 0xFC000)`: 118 x 4 KiB sectors = `0x76000` = 483,328 bytes.
- Pico flash writes are allowed only in the storage area at `0x100000+`.
- The updater never erases the whole controller chip, writes the chip key, or
  writes above `0xFC000`.

## Controller flash map (1 MiB BR23 internal flash)

| Region | Range | Note |
|---|---|---|
| Boot chain / headers | `0x00000..0x85FFF` | never touched |
| Slot B (`g7pro-slot.bin` written here) | `0x86000..0xFBFFF` | only write window; 118 sectors |
| VM | `0xFC000..0xFDFFF` | never touched |
| BTIF | `0xFE000..0xFEFFF` | never touched |
| key_mac | `0xFF000..0xFFFFF` | never touched |

`g7pro-slot.bin` (current fresh `81cc1c6` build) is 427,959 bytes
(0x687b7), SHA-256 `01f18db57d201be640529c831aeeaa9de7130c77baa484d55a332011fd113eaf`.
It writes `ceil(427959 / 4096) = 105` sectors = 430,080 bytes starting at
`0x86000`, ending at `0xEF000`; the last sector is 0xFF-tail padded.  The
remaining slot-B space to `0xFC000` is untouched.

## Pico flash layout (2 MiB QSPI, raw store in last MiB)

| Offset | Size | Use |
|---|---:|---|
| `0x100000` | 4 KiB | storage header sector (`G7pStorageHeader` at offset 0) |
| `0x101000` | 16 KiB | `br23loader.bin` area (11,264 B used; upload padded to 3 sectors) |
| `0x105000` | `0xFB000` | controller slot-B image area (max usable `0x76000`) |

The updater firmware occupies `0x000000..0x0FFFFF`.  All Pico store writes
are 4 KiB-aligned, guarded against offsets below `0x100000`, and executed on
core 0 through `flash_safe_execute()` (core 1 calls
`flash_safe_execute_core_init()` at startup).

## Storage header (`G7pStorageHeader`, 64 bytes packed little-endian)

| Offset | Size | Field |
|---:|---:|---|
| 0 | 4 | magic `"G7PF"` |
| 4 | 2 | version = 1 |
| 6 | 2 | state: 0 EMPTY, 1 PENDING, 2 DONE, 3 FAILED |
| 8 | 4 | loader_len (must equal `0x2C00` = 11,264) |
| 12 | 4 | loader_crc (CRC32 of actual loader bytes in XIP) |
| 16 | 4 | image_len (1..`0x76000`) |
| 20 | 4 | image_crc (CRC32 of actual image bytes in XIP) |
| 24 | 4 | app_addr (must equal `0x86000`) |
| 28 | 4 | header_crc (CRC32 over bytes `0..27`) |
| 32 | 32 | reserved zeros |

Header CRC is zlib-compatible CRC32 (`g7p_crc32`, Python `zlib.crc32`).  The
rest of the 4 KiB header sector is programmed as `0xFF`.  Erased flash reads
as all `0xFF` -> `hdr=0 state=EMPTY`.  `scommit` recomputes both CRCs from
Pico XIP and writes PENDING; auto-flash revalidates them before touching the
controller and marks DONE/FAILED afterwards.

## Update path guards

1. Host `g7p.py` by default checks the stock backup size/SHA-256 and the
   loader size/SHA-256 before any mutating command (`--no-backup-check` exists
   only for explicit synthetic tests).
2. Image must be non-empty and `<= 0x76000`; padded sectors must fit the
   slot-B area.
3. `sloader`/`simage` require 4 KiB-aligned offsets, 4096-byte payloads, and
   match the per-sector CRC32 before programming Pico flash.
4. Core 1 verifies BR23 loader upload, chip key `0x4317`, device type `3`
   (SPI0 NOR), flash ID `0xcd7114` (1 MiB) before erasing/writing slot B.
5. `jl_flash_write_sector` range-checks `[0x86000, 0xFC000)` and requires
   4 KiB-aligned sectors; each sector is erased, written in 256-byte
   LoaderV2 chunks, then read back and verified.
6. Only after all sectors verify does core 1 send `RUN_APP`; core 0 then
   persists `DONE`.  Any failure persists `FAILED` with the error code/phase.

## Expected hashes and sizes

| Artifact | Size | SHA-256 / CRC |
|---|---:|---|
| Stock full controller backup (`controller-v255-full-flash.bin`) | 1,048,576 B | `e158b1b4f264257bd62555f9d53393661d88e289457e773868d870e3f640bc16` |
| `br23loader.bin` | 11,264 B | `7384429e33ee1f340fbffe46aa928a0099c163e1374a40f6f9f27468a6f16ddf` |
| Fresh `81cc1c6` `g7pro-slot.bin` | 427,959 B | `01f18db57d201be640529c831aeeaa9de7130c77baa484d55a332011fd113eaf` |
| `g7p_br23_flasher.uf2` (local build) | 178,176 B | `c17e4886f42abe22bc47aa9ab8366dd972ca1e4b3b986484d2624005fba7a629` |
| `g7p_br23_flasher_hostonly.uf2` (local build) | 171,008 B | `5ac75500ea9500d52022e2f36327750f0bc349d70ce646087dcf436d44fbd86d` |

The UF2 hashes correspond to the local toolchain build recorded here; rebuild
hashes may change with compiler/SDK updates.  The backup, loader, and slot
image hashes are the safety-relevant ones.

## Recovery / restore

- If auto-flash fails before `RUN_APP`, the controller stays in BR23 UBOOT
  (`4c4a:2342`); fix the cause and re-stage with `clear` + `stage`/`flash`.
- If the controller application boots badly, use the official
  Home+Menu-at-boot UBOOT combo or this Pico flasher (with a known-good slot
  image) to restore; the verified full backup and chip identity are the
  ultimate recovery reference.
- Never restore or write a dongle image to the controller or vice versa.
