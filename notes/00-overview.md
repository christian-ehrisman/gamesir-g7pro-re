# GameSir G7 Pro + 2.4 GHz dongle — overview

## Current status (2026-12-28)

Our own controller firmware (`impl/g7pro-fw/`) runs in slot B and is the daily driver; stock is
restorable from the full backup. Working on the device, live-tested:

- **Outputs:** Bluetooth Classic composite HID (gamepad + keyboard + mouse + media) to Mac and
  Windows, the custom 2.4 GHz dongle (`impl/g7pro-dongle/`, XInput receiver for Windows, notes/25),
  host select and reconnect (notes/21), rear-switch modes (notes/24).
- **Inputs:** Hall triggers (13), sticks with drift re-zero (14), gyro engine (19), LED ring (17),
  power/battery/sleep (22), rumble (23); every physical value is in the register (16).
- **Configuration:** EEPROM config blob v1-v3 with remap, shift layers, turbo/latch, gyro and
  **macros M1-M8** (notes/18), edited in the browser workbench (`scripts/g7.sh ui`, notes/12) or
  from plain language with the `g7-config` skill (`scripts/g7.sh config`, incl. live `try`).
- **Tooling:** `scripts/g7.sh dev-cycle` (Mac-only build → guarded flash → verify → test loop),
  Pico USB_KEY recovery flasher (`tools/pico-br23-flasher/`, skill `pico-br23-flasher`).

Open / paused: Moonlight streaming over Mac BT (paused by the user), the wired gamepad
(`G7_WIRED_HID`, built but not live-verified), host battery reporting, the legacy
`g7_engine.c` path (used only when no config is stored). Open hypotheses: `HYPOTHESES.csv`.

## Notes index

| note | topic |
|---|---|
| 00 | this overview |
| 01 | firmware acquisition and unpacking |
| 02 | stock controller firmware v2.55 |
| 03 | stock dongle firmware v1.57 |
| 04 | path to custom firmware (original plan) |
| 05 | UBOOT update path and full stock backup |
| 06 | macOS build chain and environment |
| 07 | stock firmware RE map |
| 08 | SDK target bring-up |
| 09 | course corrections |
| 10 | JieLi SDK, UBOOT/LoaderV2 and Pico-PIO-USB reference (read before searching `third_party/`) |
| 11 | stage-2 Classic BT composite HID plan |
| 12 | workbench UI/UX and transport spec |
| 13 | Hall triggers |
| 14 | analog sticks |
| 15 | 2.4 GHz dongle backlog (superseded by 25) |
| 16 | **physical-compensation register** |
| 17 | LED ring |
| 18 | config protocol, blob, remap engine, macros |
| 19 | IMU, gyro engine, BT report pacing |
| 20 | stock IMU processing and calibration |
| 21 | controller side of the dongle: mode switch, host select |
| 22 | power, sleep, battery |
| 23 | rumble |
| 24 | operating modes and the rear switch |
| 25 | custom dongle firmware (**hard rules for the dongle**) |
| 26 | OpenSir cross-check |

## Background (2026-12-19)

First-pass status at the time: firmware acquisition, first-pass analysis and PCB identification
done. The sections below are kept as the original record.

## Target

- Retail label: **GameSir G7 Pro** ("GameSir-G7 Pro"), FCC ID `2AF9S-G7PRO`,
  IC `23502-G7PRO`, serial label `12608670020174`.
- 2.4 GHz dongle: **GameSir-G7 Pro Dongle**, FCC ID `2AF9S-G7PRODONGLE`.
- User goal, in priority order:
  1. On-device custom/QMK-like firmware giving full keyboard/mouse/gamepad HID
     output over **Bluetooth**, no drivers or host-side programs; Windows + macOS
     required, iOS optional.
  2. First acceptable sacrifice: custom dongle / RP2040-class intermediary.
  3. Second acceptable sacrifice: host-side driver or third-party software.

## Hardware / SoC

- Controller mainboard: `SL-3103A-main-V1.22` (public report, see
  kagaimiq/jielie issue #14), 24 MHz crystal, MCU marking `XC1 / BP2M514`,
  **QFN52 6x6 mm, 13 flat pads/side** (not QFN32/LQFP; re-verified on
  close-up crops and consistent with the issue #14 52-pin report).
- MCU family: firmware `CHIP_NAME=AC695X`, `CHIP_VERSION=A,B,D,E,G`,
  **JieLi BR23** (`pi32v2` DSP core, 1 MiB flash internally; no external
  flash IC visible). The bonded pin set matches **AC6354B-class AC635N**
  (audio-less AC695N sibling) QFN52: it exposes PA10, PA13-15, PC0-2/3/4/5/7,
  PB4/PB6, PR0/PR1 and all motor/ADC pads used by stock firmware. AC6954C
  lacks PA10/PA13-15 and AC6956C-QFN32 has far fewer pins. Exact commercial
  flash-size/order suffix is still unconfirmed (the AC6354B datasheet does not
  state flash size; the unit reports 1 MiB / 8 Mbit).
- PCB observations (three supplied photos + enhanced crops; no hardware
  modified):
  - MCU: JieLi logo + `XC1`; faint second line present but illegible (shape
    consistent with `BP2M514`), QFN52 flat pads, no gull-wing leads.
  - 8-pin IC by the thumbstick housing: Alpha & Omega (AOS) marking
    `4C57AN` (line 2 `2518`), **DFN/USON power MOSFET/load switch, not
    flash or EEPROM**.
  - 3-pin SOT-23 near the center screw marked `2TY` (likely S8550 PNP
    transistor).
  - Small 14/16-pin LGA/QFN IMU in the center of the board below Share
    (marking illegible); two `100 10V FVK` 100 uF/10 V SMD caps; no
    external SPI NOR flash or crystal visible in these front views. IMU,
    EEPROM 24C64, SCC/auth chip and crystal are on hidden/reverse areas or
    under the stick housings.
  - No test pads or debug UART headers legible in these three views.
  - Official FCC Internal Photos (doc 8420178) page 1 shows the full top
    board: `GAMESIR` silkscreen, USB-C (top center), 3.5 mm jack (bottom
    center), two rumble-motor connectors, battery connector, yellow SMD LEDs,
    and the 1200 mAh 3.7 V battery (`2023.03.31`). No separate top-side IMU,
    SPI flash, audio codec or motor driver visible; MCU markings washed out.
    Pages 2-3 (likely rear views) not yet extracted.
- Dongle: also **JieLi AC695X (BR23)** in `apps/dongle` configuration,
  512 KB flash per `isd_config.ini` (the `.ufw` carries four flash images for
  the supported chip variants A/B/D + loader).
- Both official firmware images were recovered from the GameSir Nexus 2.6.7.0
  package already installed on `cpc` (see `01-firmware-acquisition.md`).

## Live USB state on `cpc` (Windows 11 26100)

- Connected via dongle right now as:
  - `USB\VID_3537&PID_6701`, `bcdDevice = 0x0157` (dongle firmware **1.57**),
    bus-reported name **"GameSir-G7 Pro"**.
  - Composite USB device, two interfaces:
    - `MI_00` = HIDClass "GameSir-Controller" → child `IG_00` HID gamepad.
    - `MI_01` = HID composite: Keyboard, Consumer Control, Mouse, and a
      vendor-defined HID collection.
- `3537:6701` is one of the dongle firmware's own compiled USB identities and
  matches the composite keyboard/mouse/gamepad HID descriptor set in the dongle
  image (see `03-dongle-firmware-v157.md`). It is the "HID game / PC Wireless"
  presentation where keyboard/mouse output is exposed.
- Registry still contains older G7 Pro identities from earlier sessions
  (`109b`, `109c`, `100a`, `1022`, `0575`), consistent with this same unit
  having been cycled through modes.
- Installed software: GameSir Nexus 2.6.7.0 is present as an MSIX package in
  `C:\Program Files\WindowsApps\GuangzhouChickenRunNetwor.16460D2A87234_2.6.7.0_x64__0zmrycy25r4k8`
  (no Start-menu uninstall entry); no GameSir Connect. Python 3.11 is available
  on cpc.

## Artifacts (all under `binaries/g7pro-official/`, gitignored)

| Artifact | sha256 |
|---|---|
| `nexus-2.6.7/HJC.GameSir.Nexus2_0.dll` (77,817,856 B, contains firmware) | `a0fa8604c8b947964b0b2d90c7aa225f6b00684463ab6089bf05afcbbbdf2b81` |
| `nexus-2.6.7/JL_Upgrade_Gip.dll` | `48385268c56638d953b60796ad76d950f6f1c104b1450fd48f42d0911af8ce37` |
| `G7_Pro_Tri-Mode_2.07_Flash_Tool_-_PID_Protected.exe` (UPX-packed, secondary source) | `8aab9805250a21d7ae9006878695b2868f37cb0849ec56c1fa19bb69d67ef6e2` |
| `nexus-2.6.7/carved/Core/FirmwarePackages/G7Pro/PCWireless/JS_3103_DV_V255_Key/JS_3103_DV_V255_Key.ufw` (controller 2.55) | `ee89848960616c3e5a5abb3991af5e37552cdd7e82233be93345924e7b8e91d1` |
| `nexus-2.6.7/carved/Core/FirmwarePackages/G7Pro/PCWireless/JS_3103_DG_V157_Key/JS_3103_DG_V157_Key.ufw` (dongle 1.57) | `8778c87d50bb459cde6f8557203c0cf2becefdcdf586d9ad4ed3fed3a3bf5234` |
| `extracted/controller-v255/dec/app.bin` (391,684 B) | `aaa9b8f29fc4025f426d6acd5d813d59da7c83d45a590eadf3ffeae9edda49c9` |
| `extracted/dongle-v157/dec/app.bin` (247,164 B) | `d48882907cc7a1f4c0bb967b64e1072b99554c0190ba6dc6f24daf5f6c6a8f80` |
| `extracted/dongle-v157/05_br23loader.bin` (24,576 B, BR23 loader blob) | `2bf56d6d4692424aa4b3be197024dccd7356e9877ba13c8428f2dcdcc640be04` |

Other carved G7Pro firmware files for Wuchang (WFF) and ZZZ editions also exist
in the same `carved/` tree (dongle 5.21/6.15, controller 5.44/6.39); not used
yet.

## What the stock firmware already does (confirmed from images + public RE)

- Controller `app.bin` contains a full composite HID descriptor with
  **keyboard (report 0x03), mouse (report 0x09), consumer (0x02) and gamepad
  (0x01) collections** (the Android/Bluetooth mode described in
  `arcataroger/gamesir-g7-pro-bluetooth-for-macos`). So the radio and HID stack
  are capable of keyboard/mouse/gamepad over Bluetooth Classic without drivers.
- Stock also has Xbox GIP / Xbox Bluetooth / XInput / PS4 / Switch-mode code,
  per-profile remapping (incl. keyboard/mouse targets), macros, and the
  2.4 GHz link to the dongle.
- The dongle mirrors keyboard/mouse HID descriptors (`0x03`/`0x09`) and exposes
  them over USB as PID `6701` when the pad is in the HID bundle (as it is now).
- Limits of stock: fixed remap slots/macros, no QMK-style layers/combos, and
  tying keyboard/mouse output to specific modes/poll rates. Full programmability
  means replacing the controller app (and optionally dongle app) on AC695X.

## Recommended path (historical, 2026-12-19; step 2 is what was done)

1. **Stock-config baseline** (zero risk): use GameSir's own HID modes /
   Nexus or g7ctl to confirm keyboard+mouse+gamepad work over Bluetooth and
   over dongle. Good to know what already works.
2. **On-device custom firmware** (the stated ideal): port the proven AC695X
   approach from `muhchaudhary/c2-open-firmware` (same BR23 CPU, JieLi
   `fw-AC63_BT_SDK`, Bluetooth Classic HID) to the G7 Pro board. Requires a
   full stock flash backup, board pin map and iterative bring-up. `br23loader`
   and vendor package make recovery plausible.
3. **Fallback**: custom RP2040/ESP32 Bluetooth HID bridge or replacement board.

See `04-custom-firmware-path.md` for tools, safety, and open items.

## Update (2026-12-19): UBOOT backup works without opening the controller

The official button-combo firmware-upgrade mode (`Xbox + Menu` held while
powering on; the controller is battery-powered, so plugging USB-C alone does not reset it) enumerates as `4c4a:2342` "BR23 UBOOT1.00" and exposes the
1 MiB SPI NOR flash over SCSI. Full stock flash backup saved at
`binaries/g7pro-official/backups/controller-v255-full-flash.bin`
(sha256 `e158b1b4...bc16`), and the controller was reset back to normal
firmware. See `05-hardware-update-path-and-backup.md`.

## Open questions (historical, 2026-12-19; all answered since)

- Controller firmware is now confirmed live: wired PID `100A` `REV_0255` = 2.55; dongle 1.57.
- For firmware dumping/flashing tests: connect controller by USB-C cable
  directly to `cpc` (not only through dongle) and press button combos when
  asked (SHARE+MENU etc.).
- PCB: front-view photos identify the MCU as QFN52 (`XC1`, likely
  AC6354B-class) and the adjacent 8-pin AOS `4C57AN` as a power MOSFET. Still
  useful: high-res photos of both board sides (or the FCC internal-photos
  PDF, 3 pages) to read the IMU/EEPROM/SCC markings, locate the 24 MHz
  crystal, verify exact MCU second line/suffix, and find any UART/test pads.
- Confirm whether Windows can pair controller Bluetooth directly; test stock
  Android-mode keyboard/mouse over BT.
- Any preference/constraint on opening the controller / soldering (for UART or
  USB_KEY recovery if ever needed).

## Inputs (2026-12-22)

- Hall triggers: notes/13. Analog sticks: notes/14. LED ring: notes/17.
- Workbench config (remap + shift layers, `cfg` CDC protocol, EEPROM blob, preview/commit): notes/18.
- Power, sleep and battery (soft-off, wake sources, VBAT): notes/22. Rumble motors (MCPWM, output report 3): notes/23.
- Rear switch and operating modes (WIRED / CHARGE / WIRELESS, stock-like restarts, cable gamepad
  `G7_WIRED_HID`, unattended `probes/g7_modecycle.py`): notes/24. Receiver links without role
  switch (fix for the ~1 in 20 failed switch): notes/21.
- **Every physical compensation (offsets, calibrations, drift handling, timing/human-factor
  thresholds, stored calibration values): notes/16-physical-compensation-register.md.**
