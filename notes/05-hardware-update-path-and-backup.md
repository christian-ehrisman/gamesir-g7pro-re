# Official update path, UBOOT access, and full stock backup (2026-12-19)

## Result

The GameSir G7 Pro can be put into its **official firmware-upgrade mode with
buttons only** — no disassembly, no JTAG, no soldering needed:

1. Unplug USB-C from the controller.
2. Hold **Xbox (Logo/Home) + Menu** on the controller.
3. Plug the USB-C cable into the controller (connected to `cpc`) while still
   holding both, for ~3 seconds.

The controller leaves its normal `3537:100A` identity and enumerates as:

- `USB\VID_4C4A&PID_2342` — **BR23 UBOOT1.00 USB Device** (USB Mass Storage /
  SCSI).
- On `cpc` it appeared as `USBSTOR\DISK&VEN_BR23&PROD_UBOOT1.00&REV_1.00...`
  and was reachable at `\\.\HardDiskVolume9` (drive `D:` with no filesystem).

This is the same mode GameSir Nexus / the Tri-Mode Flash Tool use for firmware
updates.

## Flash read / backup

Used `kagaimiq/jl-uboot-tool` on Windows (its `scsiio/win32port.py` uses
`IOCTL_SCSI_PASS_THROUGH_DIRECT` against `\\.\HardDiskVolume9`), uploaded its
BR23 stage loader to RAM (no flash writes), then read the whole chip:

```powershell
python jluboottool.py --chip br23 --device '\\.\HardDiskVolume9' `
  "read 0 0x100000 C:\Users\chris\AppData\Local\Temp\pad_stock_full.bin"
```

Observed device facts:
- Chip: **BR23** (AC635N/AC695N series), chip key **0x4317**.
- Online SPI NOR flash: ID **0xcd7114** → last byte `0x14` = 2^20 = **1 MiB**
  (confirms physical flash capacity).
- Flash header at offset 0: `JS_3103_DV`, version **2.55**, header size
  `0xFF000`, EOFFSET 16.
- v1 of the full backup:
  `binaries/g7pro-official/backups/controller-v255-full-flash.bin`
  (1,048,576 bytes), sha256
  `e158b1b4f264257bd62555f9d53393661d88e289457e773868d870e3f640bc16`.
- The dump body around SPI `0x85000+0x1000` (`0x86000`) matches the Nexus
  `JS_3103_DV_V255` official `flash2` image except dynamic settings/VM/BTIF
  regions; live header/`uboot` blocks are also present at `0x0`/`0x1000`/
  `0x10000`. Good confirmation this is the stock 2.55 firmware plus current
  user data.

Reset back to stock firmware after the dump with the tool's `reset` command
(the expected WinError 121 timeout occurs because the chip reboots before the
SCSI command completes). Controller re-enumerated as
`USB\VID_3537&PID_100A&REV_0255` (XInput + keyboard/mouse HID composite).
This also **confirms the controller live firmware is 2.55**.

## What this unlocks

- **No hardware modification required** for backup/reflash: every firmware
  iteration can be done by re-entering the same button-combo UBOOT mode and
  writing via SCSI (`jl-uboot-tool write` or GameSir's own `.ufw` update path).
- Recovery path is still hardware-assisted only if a bad image makes the app
  crash before USB / prevents the button-combo mode from being reachable; keep
  the full backup and avoid touching the bootloader/loader partitions
  (`uboot.boot`, `key_mac`, etc.) unless necessary.
- For custom firmware parity, the plan is to keep the stock boot chain and
  replace only the app area; keep the 2.4 GHz link protocol compatible with the
  stock dongle so the dongle does not need to be modified.

## Power state / recovery notes (G7 Pro has a battery)

- The G7 Pro is battery-powered (1200 mAh pack), so **unplugging USB-C does
  not reset or power-cycle the MCU** while the controller is on. The stock
  button-combo UBOOT path only runs once during boot; replugging USB while the
  app is already running will not re-run it.
- Official G7 Pro manual power behavior: **short-press the logo/Home button
  to power on**; while on, **hold the logo button ~5 s to power off**; the
  rear **reset pinhole forces a power-off**. The mode switch has only
  **Bluetooth / Wired / 2.4 GHz** positions — there is **no Off/middle
  position** (an earlier GameSir FAQ claim quoted here was wrong). Verify the
  logo LED is off before retrying, and after a pinhole/logo power-off,
  **short-press logo to wake the controller** while USB is connected.
- To re-enter stock UBOOT: power off, hold **Xbox/Logo + Menu (three-line
  Options)** firmly, and plug USB-C into the host (or power the controller
  on) while holding both for ~5 s. Stock app checks the combo in its boot
  init loop (<=50 key scans). Our custom firmware checks early
  `g7_board_isp_combo()` (full stock board pin state since commit `81cc1c6`)
  and, in `81cc1c6`+, also at runtime in the main scan loop (30 consecutive
  combo scans). The stale Stage-2 image previously on the controller predates
  both the full pin init and the runtime check.
- Recovery aid on macOS: `probes/g7_recover_watch.py` polls for
  `/dev/cu.usbmodem*` and immediately sends the CDC `boot` console command if
  the stale image exposes CDC, while reporting any USB identity including
  UBOOT `4c4a:2342`.
- A custom image with broken USB can still cause a Code 43 "Device Descriptor
  Request Failed" entry on Windows (`VID_0000&PID_0002`) because the app
  enables the USB pull-up before a later clock/BT fault; this is not UBOOT.
  The stale Stage-2 image on the controller (96 MHz early clock, unguarded
  `clk_set("sys", 24 MHz)` at BT init, shared boot/IRQ stack, old early combo)
  is consistent with that failure mode.

### Stale Stage-2 recovery status (2026-12-20)

- The controller currently holds an intermediate Stage-2 image (pre-`ae8a675`
  clock/stack fixes, pre-`81cc1c6` combo hardening). It previously appeared on
  `cpc` as Code 43 `VID_0000&PID_0002`; after user power-cycle + Home+Menu
  attempts (~6 tries on native USB and on the `VID_2109&PID_2822` hub port 3
  that previously hosted UBOOT) a fresh read-only `cpc` scan (2026-12-20
  11:35–11:37) found it **still present and failing enumeration** on a
  different hub:
  - `USB\VID_0000&PID_0002\9&23284E49&0&4`, Status Error,
    `CM_PROB_FAILED_POST_START` (Code 43 "Device Descriptor Request Failed"),
    location `Port_#0004.Hub_#0005`, parent `USB\VID_05E3&PID_0608\
    8&2EFE0359&0&3` (05E3:0608 USB 2.0 hub on root port 3 / Hub_#0001).
  - Kernel-PnP warning Id 1011: "Device USB\VID_0000&PID_0002\9&23284e49&0&4
    has been surprise removed as it was reported to be failing" repeated
    ~0.5–5 min (11:19:26, 11:20:04, 11:22:22, 11:23:01, 11:24:03, 11:25:07,
    11:26:06, 11:29:05, 11:29:52, 11:34:47, 11:35:51); device was present
    again at 11:37:10. FirstInstallDate 11:19:26, LastArrivalDate 11:34:47.
  - Previous Code 43 instance on the old port:
    `USB\VID_0000&PID_0002\9&2E5F6FA0&0&3` (hub 7 port 3) arrived 11:07:40,
    removed 11:12:16. The old UBOOT instance was
    `USB\VID_4C4A&PID_2342\9&2E5F6FA0&0&3` (hub 7 port 3) on 12/19 14:03–14:05.
  - The only other GameSir device is the dongle
    `USB\VID_3537&PID_109C\000008A6AD1475BD` on the `2109:2822` hub port 4
    (`Port_#0004.Hub_#0007`, arrived 11:00:41, Status OK, `dc1-controller`).
    Hub port 3 is empty; no `4C4A:2342`, no BR23 disk, no COM port.
- This proves the controller **is powered** and the stale image reaches
  `g7_usb_start()` (USB pull-up enabled), but every descriptor request fails
  — consistent with the bad 96→24 MHz clock switch/shared-stack defect, not a
  wake/power-off problem. The Mac CDC watcher only helps if a different host
  gets the CDC descriptor; on CPC it never gets past `0000:0002`.
- Software recovery paths: (1) wake the controller with a short logo press on
  Mac while `probes/g7_recover_watch.py` watches for CDC `3537:01ab` and
  auto-sends `boot`; (2) try short pinhole taps to accumulate
  `g7_guard_boot()`'s `.g7_noinit` run counter if they are warm resets rather
  than full power-offs (unverified). `boot` console exists in the stale image,
  but only works if USB CDC enumerates before the bad clock/BT step.
- Hardware fallback if no USB appears: BR23 boot-ROM `USB_KEY` recovery
  (`0x16EF` bit-serial key on D+/D- via an external MCU) as documented in
  `third_party/c2-open-firmware/tools/usbkey-mega2560/README.md`; no
  controller opening/soldering needed, but requires an Arduino Mega/RP2040/
  ESP32 and a USB cable tap.
- Prepared RP2040/Pico injector: `tools/usbkey-pico/` (firmware + no-solder
  wiring + CPC procedure). It drives D+/D- open-drain with switchable 1 kOhm
  pull-ups, confirms both lines low for 400 us (real ACK is 1-2 ms; host port
  reset is >=10 ms), removes its pull-ups immediately, and only reports
  success when the chip's own D+ pull-up rises for the ROM's SOF check. The
  PC stays wired as USB host through a tapped cable; after ACK it should
  enumerate `4c4a:2342`. Prebuilt UF2s (build/ is gitignored):
  - standard `GP2=D-`, `GP3=D+`, `GP4=PU_D-`, `GP5=PU_D+`:
    `tools/usbkey-pico/build/usbkey-pico.ino.uf2` (sha256 `087c3567...8f552e`)
  - pre-wired Pico-PIO-USB header `GP0=D+`, `GP1=D-`, `GP2=PU_D+`, `GP3=PU_D-`:
    `tools/usbkey-pico/build/gp0-gp1/usbkey-pico.ino.uf2` (sha256
    `92b25411...085c3c`). That header is a direct host port with no PC
    pass-through; keep the PC on the same tapped D+/D-/GND bus, add 1 kOhm
    pull-ups from GP2->GP0/D+ and GP3->GP1/D-, and leave pin 40 VBUS
    disconnected from the tapped PC VBUS (power the Pico via its own USB).
  A single-board direct plug-in updater (board as USB_KEY sender + USB host +
  UBOOT/MSC flasher) is implemented as an adaptation of the MIT
  `kurogedelic/FM-1-transporter` under `tools/pico-br23-flasher/` (see below).

### Standalone/inline Pico BR23 updater (FM-1 adaptation, 2026-12-20)

- Replaced the earlier untracked Arduino/TinyUSB-MSC draft with an adapted
  copy of FM-1 Transporter (MIT, Copyright (c) 2026 kurogedelic) at
  `tools/pico-br23-flasher/`; upstream license preserved in
  `tools/pico-br23-flasher/LICENSE`.
- Architecture: core0 native USB CDC console/data (`2E8A:000A`, CDC0 log,
  CDC1 protocol) + on-board Pico flash store (header `0x100000`, loader area
  `0x101000` 16 KiB, image area `0x105000` `0xFB000`); core1 USB_KEY recovery
  on PIO0 (GP0=D+, GP1=D-) then Pico-PIO-USB host on PIO1 -> BR23 UBOOT
  (`4C4A:2342`, INQUIRY `BR23`/`UBOOT1.00`) -> LoaderV2/raw BOT auto-flash of
  the stored slot-B image.
- BR23 protocol adaptation verified against `jl-uboot-tool`: raw 512-byte ROM
  loader upload to `0x12000`/arg `0x0001` (`menglicrypt=false`, no MengLi
  scramble before send), 256-byte LoaderV2 I/O chunks, chip key `0x4317`,
  type `3` (SPI0 NOR), flash ID `0xcd7114`, write range only
  `[0x86000,0xFC000)` (118 x 4 KiB sectors), erase/write/read-back verify per
  sector, `RUN_APP`, core0 persists header DONE/FAILED via
  `flash_safe_execute`.
- Recovery hardening: forced rekey waits for D+ low (controller power-cycle)
  then keys continuously; ACK requires data-line-low (`s==1`) + D+ rising;
  timing rotations 3/30/10 us, 24 packets/mode, console lock digits `1`/`2`/`3`
  (`a` auto, `l` help); wrong device/no mount host logic reboots rekey.
- Review fixes applied: `sloader`/`simage` publish `core0_req_pending` only
  after the full 4096-byte payload arrives (no RX_STORAGE race), core1 busy
  tracking + barriers around request handoff, Pico flash writes reject
  offsets below `0x100000`, core1 parks after auto-flash result so a
  re-enumerating controller cannot trigger a watchdog rekey race while core0
  marks DONE/FAILED, and storage/header-changing commands are rejected during
  auto-flash (`ERR busy-flash`). Follow-up hardening: both Pico flash RAM
  buffers are 256-byte aligned for `flash_range_program`, and `g7p.py`
  treats `sflash` connection drop (`TimeoutError`/`LinkError`/`OSError`) as
  the expected immediate reboot.
- Build: `sh tools/pico-br23-flasher/build.sh` clean (local pico-sdk 2.3.1,
  ARM GCC 16.1.0, Pico-PIO-USB 0.7.3 + bulk multi-xact patch, newlib lock
  shim `src/newlib_lock.c` + `pico_sync`). UF2s (local/gitignored):
  - `build/g7p_br23_flasher.uf2` 178,176 B sha256
    `c17e4886f42abe22bc47aa9ab8366dd972ca1e4b3b986484d2624005fba7a629`
  - `build/g7p_br23_flasher_hostonly.uf2` 171,008 B sha256
    `5ac75500ea9500d52022e2f36327750f0bc349d70ce646087dcf436d44fbd86d`
- Host tool `tools/pico-br23-flasher/tools/g7p.py` (pyserial via
  `uv run --with pyserial`): ping/PONG port discovery, default backup SHA-256
  check `e158b1b4...bc16`, loader size/hash check, image bounds, 4096-byte
  0xFF-padded sector uploads with CRC32, commit CRC comparison, `sflash`
  reboot + status polling to DONE/FAILED (plus `status`, `clear`, `rekey`).
  Stdlib protocol/header/CRC tests: `python3 -m unittest discover -s
  tools/pico-br23-flasher/tests` 14 tests pass.
- Docs: `tools/pico-br23-flasher/README.md`, `docs/bringup.md`,
  `docs/safety.md`, `docs/attribution.md`.
- Hardware validation is still pending (controller stale image is on CPC as
  Code 43; Pico UF2 has not yet been flashed/run on the controller).

## Next steps

1. Set up JieLi BR23 toolchain + `fw-AC63_BT_SDK` and disassemble `app.bin`
   (entry `0x1E000C0`) to map board pins/peripherals and the mode/HID table.
2. Build the custom app image (AC695X) with:
   - BT Classic HID composite: gamepad + keyboard + mouse + consumer
   - optional Xbox Bluetooth HID mode
   - USB/dongle: XInput 1000 Hz + HID keyboard/mouse path
   - QMK-like layer/macro engine stored in flash.
3. Package as raw flash image / `.ufw` for the V2.55 `JS_3103_DV` layout; test
   readback/verify and preserve stock restore via the same UBOOT path.
