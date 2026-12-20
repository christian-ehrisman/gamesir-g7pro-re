# Bring-up, recovery, and protocol notes

## Firmware boot sequence

1. `main()` sets `clk_sys` to 120 MHz (required for Pico-PIO-USB and the
   recovery PIO dividers), starts the log ring, initialises TinyUSB device
   (`2E8A:000A`, two CDC interfaces: `CDC0` console, `CDC1` data), and launches
   core 1.
2. Core 1 calls `flash_safe_execute_core_init()` so core 0 can lock it out
   around Pico flash erase/program.
3. Core 1 waits up to ~10 s for `CDC0` (console) to be opened, then prints the
   banner.  Core 0 continues serving USB data/status during this wait.
4. Core 1 reads the Pico storage header; if state is `PENDING`, it shows
   `phase=WAIT_KEY`.
5. Recovery determines the entry path:
   - **host-only build (`G7P_HOST_ONLY=1`)**: skips `USB_KEY` completely and
     runs the PIO host immediately (expects an already-attached BR23 UBOOT).
   - **forced rekey**: watchdog scratch 0 equals `G7P_REKEY_MAGIC`
     (`0x4B455931`), set by `rekey`, `sflash`, or a host-side rekey reboot.
     Recovery waits indefinitely for `D+` to be steadily low (~2 ms), prints
     `REKEY: waiting...`, then starts keying.  This is how a running/stale
     controller is power-cycled into the boot ROM.
   - **host-first**: if `D+` is already pulled up at boot, no key is sent; the
     PIO host attaches directly, expecting a running UBOOT.  A wrong device or
     missing mount causes a rekey reboot.
   - **cold key**: otherwise recovery starts sending `USB_KEY` immediately.
6. Recovery (`recovery.c`) drives `GP0=D+` (clock) and `GP1=D-` (data) with
   PIO0, polarity A, key word `0x16EF` MSB-first.  It looks for the BR23 ACK
   (`D-` held low, `s==1`), then releases the bus, waits for the chip's own
   `D+` pull-up (500 ms timeout, false ACK resumes keying), and emits 1 ms
   `SOF` pulses until the PIO host takes over.
7. After handoff, `g7p_pio_host_start()` initialises Pico-PIO-USB on PIO1.
   Descriptor probing expects VID/PID `4C4A:2342`; INQUIRY must report vendor
   `BR23`, product `UBOOT1.00`.  Any other USB device on the port triggers a
   rekey reboot.  If no UBOOT mounts in host-first mode, recovery rekeys; in
   keyed mode it retries the host up to 3 times, then rekeys.
8. TinyUSB host raw BOT (`pio_host.c`) is used directly on the MSC bulk
   endpoints (no TinyUSB MSC class): first CBW is delayed 1500 ms after mount,
   INQUIRY retries every 300 ms up to 30 attempts.

## Auto-flash sequence

When the Pico storage header is `PENDING` and UBOOT is ready
(`g7p_host_uboot_ready()`), core 1 (`g7p_flash.c`):

1. locks storage (`g7p_flash_locked()`); any later mutating storage/header
   command is rejected with `ERR busy-flash`;
2. verifies header magic/version/CRC, `app_addr=0x86000`, loader length
   `11264`, image bounds, and recomputes loader/image CRC32 from Pico XIP;
3. loads `br23loader.bin` from Pico XIP into RAM and uploads it raw (512-byte
   ROM `mem_write` blocks, after ROM-stage `jl_crc_cipher` per transfer like
   WL82; no MengLi scramble before sending) to load address `0x12000`, arg
   `0x0001`;
4. queries LoaderV2 identity and requires chip key `0x4317`, device type `3`
   (SPI0 NOR), flash ID `0xcd7114` (1 MiB);
5. for each 4 KiB image sector (0xFF-tail padded on the last sector): erase,
   write (256-byte LoaderV2 chunks), read back and compare/CRC verify;
6. sends `RUN_APP`, parks core 1 (stopping TinyUSB host tasks so the
   re-enumerated controller cannot trigger a wrong-device rekey race), and
   leaves a result for core 0;
7. core 0 marks the storage header `DONE` (success) or `FAILED` (error) using
   `flash_safe_execute`.

Status phases: `IDLE`, `WAIT_KEY`, `WAIT_UBOOT`, `LOADER`, `INFO`, `FLASH`,
`RUN_APP`, `DONE`, `FAILED`.

Failure error codes (`err=`): `1` loader buffer load, `2` loader upload,
`3` info query, `4` unexpected BR23 identity, `5` image exceeds slot B,
`6` slot write/verify, `7` stored header/CRC invalid.

## BR23 recovery timing modes and console keys

- Key program: ~20 PIO cycles/bit; half-period divider is
  `clk_sys * half_us / 10e6`, so at 120 MHz it is `12 * half_us`
  (3 us -> 36, 30 us -> 360, 10 us -> 120).  Packet duration is about
  `32 * half_us` us; the recovery loop sleeps `33 * half_us + 5` us between
  packets.
- Auto mode rotates modes `3 us -> 30 us -> 10 us` (half-period), sending 24
  packets per timing burst (`PACKETS_PER_MODE=24`).
- Console (`CDC0`, the *non-data* Pico serial port; open it at 115200) accepts
  single-letter line commands:
  - `1` lock 3 us half-period
  - `2` lock 30 us half-period
  - `3` lock 10 us half-period
  - `a` / `A` return to auto-rotate 3/30/10 us
  - `l` / `L` log the lock-key help
- If the ACK is missed, lock one timing mode and power-cycle the controller again.
- The data port (`CDC1`, auto-detected by `ping` -> `PONG`) is separate from
  the console; `g7p.py` uses only `CDC1`.

## Device data protocol (`CDC1`)

Lines are ASCII terminated by `\n`.  Core-0 commands used by `g7p.py`:

| Command | Reply / payload |
|---|---|
| `ping` | `PONG` |
| `status` (or `sstatus`) | `OK uboot=.. mounted=.. hdr=.. state=.. loader_len=.. image_len=.. app_addr=.. loader_crc=.. image_crc=.. phase=.. done=.. total=.. err=.. current=..` |
| `sloader <off> <len> <crc32>` + 4096 raw bytes | `OK` or `ERR ...`; writes loader area sector |
| `simage <off> <len> <crc32>` + 4096 raw bytes | `OK` or `ERR ...`; writes image area sector |
| `scommit <loader_len> <image_len> <app_addr>` | `OK state=PENDING loader_crc=XXXXXXXX image_crc=XXXXXXXX` or `ERR ...` |
| `sflash` | `OK rekey` then Pico reboots; or `ERR busy-flash`/`ERR not-committed` |
| `sclear` | `OK` or `ERR ...`; erases storage header sector |
| `rekey` | `OK rekey` then reboot into forced USB_KEY |

`<crc32>` is 8 uppercase hex digits (CRC32 over the 4096-byte padded sector).
`sloader`/`simage` are only accepted when `core0_req_pending` is clear and
auto-flash is not locked; their pending flag is published only after the full
4096-byte payload has arrived.  Storage and header-changing commands are
refused while core 1 is auto-flashing.

Core-1 diagnostic commands also exist for bring-up (`info`, `read`, `runapp`,
`wsec`, `ldr`, `memw`, `memr`, `jump`) and go through the single-request
core 0 -> core 1 queue.  Normal updates should use the storage commands above;
do not issue raw diagnostic writes unless you know the slot-B limits.

## Host tool flow and troubleshooting

1. `g7p.py ping` enumerates USB CDC ports (VID/PID `2E8A:000A`), opens each
   and sends `ping`; the port answering `PONG` is the data port.
2. Mutating commands verify the full stock backup SHA-256 and loader SHA-256;
   `stage` also requires the current header not to be `PENDING`/active
   (`clear` it first if restaging).
3. Upload sectors (`sloader`/`simage`), then `scommit`; the tool compares the
   device-recomputed CRCs against `zlib.crc32` of the local files.
4. `flash` sends `sflash`, waits for the Pico to reboot and re-enumerate, then
   polls `status` and prints changes until the header state is `DONE` or
   `FAILED` (or `--timeout`).

Common situations:

- **Stuck at `WAIT_KEY`:** the Pico is in forced USB_KEY mode waiting for
  controller `D+` low.  Power the controller off (pinhole or hold Home ~5 s) or
  unplug it, then power it on/reconnect while the Pico keys.  Re-running
  `status` is safe.
- **`WAIT_UBOOT` never advances / rekey loop:** the controller did not accept
  `USB_KEY` or enumerated as the wrong device.  Lock timing mode `1` or `2`
  from the console and power-cycle the controller again; check `GP0=D+`,
  `GP1=D-`, common GND, and VBUS.
- **`ERR busy-flash`:** core 1 is already auto-flashing; wait for it to finish
  or reset the Pico.
- **`Pico flash write failed` / `FAILED`:** header is marked `FAILED`; check
  `err=` from `status`, fix the cause, `clear`, restage, and flash again.  The
  controller remains in UBOOT until `RUN_APP` is issued; restoring stock is
  always possible from the verified backup via the same UBOOT path.
- **No Pico ports:** install pyserial (`uv run --with pyserial ...`), check
  the Pico micro-USB cable, and try `--port`.
- **Host-first/host-only:** if the controller already enumerates as
  `4c4a:2342`, the host-only UF2 can attach directly without sending a key.
