# G7 Pro BR23 standalone/inline Pico flasher (RP2040)

Adapted from [FM-1 Transporter](https://github.com/kurogedelic/FM-1-transporter)
(MIT, Copyright (c) 2026 kurogedelic) for the GameSir G7 Pro / JieLi BR23
controller.  The Pico can act as the complete standalone updater for its own
USB-A host port, or as an inline USB_KEY injector while a PC stays the USB
host.

What the firmware does:

- **core 0**: native USB CDC device facing the PC (`CDC0` console, `CDC1`
  line/binary data protocol), on-board Pico flash store, status/command
  handling, and safe Pico-flash writes via `flash_safe_execute`.
- **core 1**: JieLi BR23 boot-ROM `USB_KEY` (`0x16EF`) recovery on PIO0
  (`GP0`/`GP1`), then handoff to Pico-PIO-USB host on PIO1, BR23 UBOOT
  enumeration (`4c4a:2342`, INQUIRY `BR23` / `UBOOT1.00`), raw BOT/LoaderV2,
  and automatic slot-B erase/write/read-back verification from the stored
  image.

The host tool `tools/g7p.py` checks the stock backup hash and loader hash by
default, stages padded 4 KiB sectors with CRCs, commits the storage header, and
polls auto-flash progress.

**Status:** the firmware builds cleanly and the host-side protocol/header/CRC
tests pass.  Hardware bring-up on the G7 Pro (currently a stale Stage-2 image
enumerating as Code 43 `VID_0000&PID_0002`) is the next step; see
[`docs/bringup.md`](docs/bringup.md).

## Wiring: Pico USB-A adapter

Use the standard Pico-PIO-USB host header already wired on the user's Pico:

| Pico signal | USB-A adapter | Notes |
|---|---|---|
| `GP0` (pin 1 / TX0) | `D+` (green) | PIO USB `D+` |
| `GP1` (pin 2 / RX0) | `D-` (white) | PIO USB `D-` |
| pin 40 (`VBUS`) | `VBUS` (red) | 5 V to the controller |
| pin 38 (`GND`) | `GND` (black) | common ground |
| Pico micro-USB | PC | CDC console + data, powers the Pico |

- Controller plugs into the USB-A adapter; the Pico is the USB host after the
  recovery handoff.
- Do **not** connect the controller to the PC and the Pico at the same time.
- The G7 Pro has a battery: unplugging USB-C alone does not reset a powered
  controller.  For forced `USB_KEY`, power the controller off (rear reset
  pinhole or hold Home ~5 s), or unplug it from the Pico adapter, then power it
  on / reconnect while the Pico is keying (short Home press powers it on).
- No controller opening, JTAG, or soldering is required for this path.

## Build

The wrapper uses the local pico-sdk 2.3.1, ARM GCC 16.1.0, and Pico-PIO-USB
0.7.3 under `toolchains/` (no network):

```sh
sh tools/pico-br23-flasher/build.sh
```

Outputs (local build artifacts, gitignored):

| UF2 | Size | SHA-256 (this build) |
|---|---:|---|
| `build/g7p_br23_flasher.uf2` | 178,176 B | `59ca226befe0b083750d88f8495f1d905a7554b1cecbfc7057f0e038c6d91bb0` |
| `build/g7p_br23_flasher_hostonly.uf2` | 171,008 B | `dadb94884d759732de5605dd739b4fa32f9b7f18f8ac584ef6a6347ce252da93` |

`g7p_br23_flasher.uf2` is the normal standalone/inline build.
`g7p_br23_flasher_hostonly.uf2` skips `USB_KEY` recovery and expects a BR23
UBOOT already attached (useful for host bring-up).

Flash the UF2 to the Pico in BOOTSEL mode (copy to `RPI-RP2` or `picotool
load`).  Never flash these UF2s to the controller.

Run the host-side unit tests with:

```sh
python3 -m unittest discover -s tools/pico-br23-flasher/tests -v
```

## Host tool quick start

`g7p.py` needs pyserial; use `uv` on macOS/Linux:

```sh
TOOL="uv run --with pyserial python tools/pico-br23-flasher/tools/g7p.py"

# Find the Pico data CDC port by ping/PONG (other port is the console)
$TOOL ping
$TOOL status

# Stage loader + current G7 Pro slot image into Pico storage and commit PENDING
$TOOL stage --image impl/g7pro-fw/build/g7pro-slot.bin

# Or do stage + sflash + wait for DONE/FAILED in one step
$TOOL flash --image impl/g7pro-fw/build/g7pro-slot.bin --timeout 300
```

Defaults:

- backup: `binaries/g7pro-official/backups/controller-v255-full-flash.bin`
  (SHA-256 `e158b1b4f264257bd62555f9d53393661d88e289457e773868d870e3f640bc16`,
  verified before every mutating command unless `--no-backup-check` is given);
- loader: `third_party/jl-uboot-tool/data/loaderblobs/usb/br23loader.bin`
  (11,264 B, SHA-256
  `7384429e33ee1f340fbffe46aa928a0099c163e1374a40f6f9f27468a6f16ddf`);
- image: passed with `--image`; must be non-empty and <= 483,328 B
  (`0x76000`, 118 x 4 KiB slot-B sectors).

After `flash` sends `sflash`, the Pico reboots into forced `USB_KEY` mode and
waits for controller `D+` low.  Power-cycle the controller (see wiring note
above) so the Pico can key the boot ROM; the tool then follows
`WAIT_KEY -> WAIT_UBOOT -> LOADER -> INFO -> FLASH -> RUN_APP -> DONE` via
`status` polls.

Other commands: `clear` (erase Pico storage header), `rekey` (reboot Pico
into forced `USB_KEY` mode), `status --watch`.  Use `--port /dev/...` to pick a
port explicitly.

## Documentation

- [`docs/bringup.md`](docs/bringup.md) — recovery/host/protocol flow, BR23
  timing modes and console keys, status phases, troubleshooting.
- [`docs/safety.md`](docs/safety.md) — slot-B/Pico storage limits, header
  format, write-path guards, expected hashes, recovery.
- [`docs/attribution.md`](docs/attribution.md) — MIT attribution and adaptation
  notes.

## Safety in one glance

- Controller writes are restricted to slot B `[0x86000, 0xFC000)` (118 x 4 KiB
  sectors); boot chain, VM (`0xFC000`), BTIF (`0xFE000`), and key_mac
  (`0xFF000`) are never touched.
- Pico flash writes are restricted to the storage area at `0x100000+` and run
  on core 0 via `flash_safe_execute`.
- The loader/identity is verified against chip key `0x4317`, device type `3`
  (SPI0 NOR), and flash ID `0xcd7114` before any erase/write.
- Each slot-B sector is erased, written, and read-back verified; the storage
  header is marked `DONE` only after `RUN_APP`, `FAILED` otherwise.
