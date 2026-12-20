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
- To force a real power-off: slide the rear mode switch to its **off/middle**
  position (GameSir FAQ: middle position turns the controller off), or press
  the **rear reset pinhole** with a paperclip (~4 s) to force power off. Verify
  the logo LED is off before retrying.
- Then hold **Xbox/Logo + Menu (three-line Options)** firmly and plug USB-C
  into the host (or power the controller on) while still holding both for
  ~5 s. Stock app checks the combo in its boot init loop (<=50 key scans);
  custom firmware checks early `g7_board_isp_combo()` and, since this fix,
  also at runtime in the main scan loop (30 consecutive combo scans).
- A custom image with broken USB can still cause a Code 43 "Device Descriptor
  Request Failed" entry on Windows (`VID_0000&PID_0002`) because the app
  enables the USB pull-up before a later clock/BT fault; this is not UBOOT.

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
