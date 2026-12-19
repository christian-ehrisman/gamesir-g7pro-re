# Dongle (2.4 GHz receiver) firmware — JS_3103_DG V1.57

Artifact: `binaries/g7pro-official/extracted/dongle-v157/dec/app.bin`
- sha256 `d48882907cc7a1f4c0bb967b64e1072b99554c0190ba6dc6f24daf5f6c6a8f80`
- 247,164 bytes, JieLi **AC695X (BR23)**, XIP entry `0x1E000C0`.
- Build path in app.bin is the same GameSir/JieLi demo-board path as the
  controller: `E:/lyp/lyp/data/JS/3103/PRO/Device/JS_3103_XB1_Wireless_Audio_Device_Main/cbp_out/apps/dongle/board/br23/board_ac695x_demo.c`.
- Same `isd_config.ini` structure: PID `JS_3103_DG`, VID 1.57, FLASH_SIZE
  512K, EOFFSET 1, VLVD 7, CHIP_VERSION A,B,D.
- Extras vs controller: `.ufw` includes `br23loader.bin` (24,576 B, sha
  `2bf56d6d...be04`) and `ota.bin` (215,094 B, sha `4633e4c3...fdc8`).

## Dongle ↔ pad relationship

- 2.4 GHz link is GameSir's own protocol over BT radio (strings
  `DONGLE_IS_MASTER`, `DONGLE_IS_SLAVE`, `RX XBOX DEVICEID`, `rx dongle flag`,
  `IS PC Mode`, `IS XBOX Mode`, audio `sbc_dec_start`, etc.).
- Dongle does not hold profiles itself; it relays the pad's HID/config
  traffic (per previous gamesir-linux-tools/Deadband research).
- Dongle identity can change to match the pad's mode (Xbox GIP / XInput /
  Android/HID).

## USB identities compiled into dongle app

Device descriptors found (VID `0x3537` unless noted):

| offset | PID | bcdDevice | notes |
|---|---|---|---|
| `0x011b5a` | `0x014c` | 0x0157 | no serial |
| `0x011d6d` | `0x0575` | 0x0157 | iMan=1,iProd=2 — no-pad/idle receiver identity (OpenSir factory HID B) |
| `0x0134da` | `0x1022` | 0x0100 | older-generic desk (no pad?) |
| `0x0134ec` | `0x0157` | 0x0157 | |
| `0x0134fe` | `0x015a` | 0x0157 | |
| `0x013510` | VID `0x20d6`, PID `0xa711` | 0x0100 | standard Xbox-ish PID/VID pair (for Xbox compatibility mode?) |
| `0x013522` | `0x1004` | 0x0157 | dongle config identity (XInput+keyboard/mouse style) |
| `0x013546` | `0x100a` | 0x0157 | XInput + keyboard/mouse interface |
| `0x013558` | **`0x6701`** | **0x0157** | **live identity on cpc** — HID composite mode |

Current device `USB\VID_3537&PID_6701&REV_0157` matches the `0x6701` descriptor
exactly (`bcdDevice 1.57`). Strings at `0x13d38` read
`user_usb_dongle_PID = %x`, and `0x1495f` / `0x13e75` switch modes.

## HID descriptors in dongle app

- `0x011a74`/`0x011b75`/`0x011c20`/`0x011d06`: gamepad report 0x01 variants
  (XInput / GIP / 2.4G relay).
- `0x011af3` vendor `0xF0FF` report `0x43` (in) / `0xA2` (out) (Xbox/GIP).
- `0x011c97` vendor `0xF0F0` reports 0xF0.. (Debug/config?)
- `0x011d7f` consumer control, report `0xDD`, only Volume Up/Down.
- `0x011dc2` vendor `0xFFF0` reports `0x10`/`0x12`/`0x0F` (GameSir config/telemetry).
- `0x011dfa` Xbox GIP composite (283 B), `0x011e60` Xbox extension (180 B).
- **`0x016aea` keyboard**, report ID `0x03` (same descriptor as controller's
  `0x02fdd5`).
- **`0x016b4b` mouse**, report ID `0x09` (same as controller's `0x02fe36`).
- `0x016b91` vendor `0xFFF0` reports `0x10`/`0x12`/`0x0F`.

This matches the live Windows enumeration of `6701`:
MI_00 HID gamepad (+ IG_00) and MI_01 keyboard, consumer, mouse, vendor-defined.
So in `6701` mode the dongle is explicitly exposing the pad's keyboard+mouse+
gamepad HID interface (the same composite Android/HID descriptor family seen
in the controller). That means the user's existing setup already routes
keyboard/mouse/gamepad events through the dongle when the pad is in this HID
bundle.

## Notes / open

- Verify whether `6701` mode is triggered by a keyboard/mouse bind or 1000 Hz
  setting (per g7ctl/Deadband research, the HID interface appears when the
  active profile uses a keyboard/mouse binding or 1000 Hz; wired equivalent
  controller PID `0x6700`, dongle PID `0x6701`).
- Dongle firmware has its own `br23loader.bin` + UBOOT; do NOT cross-flash
  controller firmware into the dongle (different FLASH_SIZE/partitioning).
- Check whether custom dongle firmware is needed at all: stock dongle already
  relays HID keyboard/mouse; if custom pad firmware emits standard HID reports
  the stock dongle may forward them (to test).
