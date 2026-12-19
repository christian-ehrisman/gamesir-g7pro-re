# Controller firmware — JS_3103_DV V2.55 (stock GameSir G7 Pro)

Artifact: `binaries/g7pro-official/extracted/controller-v255/dec/app.bin`
- sha256 `aaa9b8f29fc4025f426d6acd5d813d59da7c83d45a590eadf3ffeae9edda49c9`
- 391,684 bytes, JieLi AC695X/BR23 (`pi32v2`), XIP entry/base `0x1E000C0`
  (per `app_area_head` / isd ENTRY).
- Build path string in app:
  `E:/lyp/lyp/data/JS/3103/PRO/Device/JS_3103_XB1_Wireless_Audio_Device_Main/cbp_out/apps/dongle/board/br23/board_ac695x_demo.c`
  (same path appears in dongle app.bin; GameSir built both from the JieLi
  SDK `apps/dongle` demo board).
- Also extracted: `cfg_tool.bin` 900 B (`b4b647e9...`), VM/BTIF/PRCT regions,
  `tone.blk`, `eq_cfg_hw.bin.blk`.

## Stock capabilities seen in strings (not yet disassembled)

- Modes/mode transitions: `wireless pc`, `wire xinput`, `wire android`,
  `wireless ps4`, `wire xbox one`, `wire xbox one with audio`, `wire ps4`,
  `wireless 24g Mode`, `wire xinputhid` / `xinputhid app mode`,
  `xinput app mode`, `android mode change`, `Xbox Bluetooth Gamepad`,
  `Game Pair Mode`, `HORIPAD STEAM` (SDP name), `XboxOneSpeakerVol`, UAC audio.
- `gamesirapp` handshake string (`gamesirappenc NULL`) and config/telemetry
  protocol; `Nexus`-style profiles/macros.
- `qmi8658 err!` (IMU), `lsm6ds3`/`lsm6dsvd` drivers also compiled in.
- `xbox_gip_upload`, `xbox_gip_upgrade_enter`, `xbox_upgrade_mode` etc.
- SDP records embed names: **"GameSir-G7 Pro"** (VID `0x3537`, PID `0x1022`),
  **"Game Pair Mode"** (VID `0x3537`, PID `0x1022`), **"Xbox Bluetooth
  Gamepad"** (PID from Xbox range), and a "Gamesir    " product string.
  At `0x28238` a combined string `Game Pair Mode` + `GameSir-G7 Pro`.

## USB device identities compiled into controller app

Scanning for 18-byte device descriptors (all VID `0x3537`, bcdDevice `0x0255`):

| offset | PID | notes |
|---|---|---|
| `0x026411` | `0x5437` | iMan=1, iProduct=2, no serial — OpenSir's "factory HID A" |
| `0x0287a6` | `0x1022` | bcdUSB 0x0111, no manufacturer string, iProduct=2, iSerial=3 — native GameSir/GIP identity |
| `0x0287ca` | `0x1003` | XInput / White Trimode wired config identity |
| `0x0287dc` | `0x0158` | (variant) |
| `0x0288a2` | `0x100a` | XInput + keyboard/mouse interface identity |
| `0x0288b4` | `0x6700` | HID game mode (wired counterpart of dongle 0x6701) |

(Also registry history on cpc saw `109b`/`109c`, which are other editions'
config identities; current stock 2.55 build uses 0x6700/0x6701 for HID mode.)

## HID report descriptors in controller app.bin

Offsets are in `app.bin`; `probes/hid_desc_scan.py` parsed them.

- **Android/Bluetooth composite** (matches macOS repo's BT mode):
  - `0x02fc72` gamepad, report ID `0x01` (axes + hat + buttons)
  - `0x02fdd5` **keyboard**, report ID `0x03` (8-byte key bitmap + report)
  - `0x02fe1c` consumer control (3-byte page `0x0C`, report ID `0x02`)
  - `0x02fe36` **mouse**, report ID `0x09` (5 buttons + X/Y/Wheel)
  - `0x02fe7c` vendor page `0xFFF0`, report IDs `0x10` in / `0x12` in /
    `0x0F` out (GameSir config channel)
  - Nearby `0x02fbcc`, `0x02fc4b` (vendor 0xF0FF report 0x43/0xA2) belong to
    the GIP/Xbox-style side.
- **Second composite set** (`0x030627` consumer report 0x02, `0x03065a`
  gamepad report 0x07, `0x0306bb` keyboard report 0x01, `0x0306fd` mouse
  report 0x06) — another mode's descriptor (likely USB HID/android variant).
- **Xbox-style descriptor set**: `0x030450` (283-byte, 4 collections, axes
  16-bit, triggers, vendor feature/output, includes `Windows.Xbox.Input.Gamepad`
  SDP/Windows descriptor nearby at `0x030388`), `0x03084e` (334-byte, 5
  collections; includes consumer/feature reports; used in Xbox BT / GIP
  modes), plus `0x030d5b`, `0x03101a`, `0x0312df`, `0x0315c7` variants.
- Also `0x02f521` plain 78-byte gamepad descriptor (11 buttons, hat, 6 axes).

**Key takeaway:** stock firmware already contains standard HID keyboard and
mouse collections in its Bluetooth/Android HID presentation and a 0x01 gamepad
collection, plus Xbox BT/GIP. So the hardware/radio/SDK can do the desired
"keyboard + mouse + gamepad over Bluetooth, no drivers" at the HID level; the
missing piece is open custom logic (QMK-like layers/macros) rather than radio
capability.

## Stock report pipeline, protocol modes and mode↔PID map (verified)

Per-tick input/profile/report builder `0x1e57208` (boot-RAM `0x02005144`,
called from `keyscantask` loop `0x1e1e846` and `joypadtask`); details in
`notes/07-stock-firmware-re-map.md` §4.12/§4.12.1. Summary:
- Mode enum helper `0x1e0212c`: `b[0xf980+0x58c]`→4 (`b[+0x32c]==0` PID
  `0x1003`, else PID `0x0158`), `b[+0x588]`→6 (PID `0x100a`, XInput 20-byte
  report, product string "Xbox 360 Controller for Windows"), `b[+0x41c]`→5
  (PID `0x1022`, 37-byte `0x43` report + 10-byte fallback), `b[+0x420]`→8
  (PID `0x6700`, 17-byte HID-style report), `b[+0x580]`→PID `0x5437`
  (64-byte vendor-feature report); default PID `0x1022`.
- Device descriptor selector `0x1e00d6a` picks 18-byte records from table
  `0x1e28866` (all VID `0x3537`, bcdDevice `0x0255`) or `0x1e264d1` for
  `0x5437`; PID↔mode mapping confirmed by matching mode branches to
  descriptor offsets (`+0x24` 1003, `+0x36` 0158, `+0xfc` 100a, `+0x10e`
  6700, base 1022).
- Shared 64-byte outgoing buffer `0x109fc`; send wrapper `0x1e1db5c`
  (transport `0x1e04a1c`); internal report `0x10cfc`; output array `0x11604`.
- Mode 6/5/4/8/PID5437 layouts and all hat tables verified from vendor
  disassembly (§4.12.1 of note 07).
- Default profile initializers (`0x1e0a9a8` etc.), button/trigger/axis/action
  remap-descriptor layout, custom toggle/action-byte engine (`0x1e1ab2c`,
  `0x1e1ac50`, `0x1e1aaca`, `0x1e1a4c0/6ae/aa58/aaa0`), latch/state bit
  masks (`0x1e1a028/0b0/2b0/3c2`) and logical-state/output-slot maps are
  vendor-verified in note 07 §4.12.2.

## Disassembly map update (see `notes/07-stock-firmware-re-map.md`)

First-pass static map and verified Mac tool workflow are in
`notes/07-stock-firmware-re-map.md`. Key conventions:
- Descriptor offsets above (e.g. `0x02fdd5`) are `app.bin` **file offsets**;
  XIP VA = `0x1E000C0 + offset`.
- Code lives in three regions (`0x0:0x25800`, `0x32c00:0xac00`,
  `0x3dc00:0x1f800`); entry `0x1e000c0` copies the last `0xda00` bytes
  (file `0x52004..0x5fa04`, VA `0x1e520c4..0x1e5fac4`) to RAM 0, so that
  block runs relocated (`ram = VA - 0x1e520c4`, alias `0x02000000+ram`).
- `main` is `0x1e486ee`; it creates the `app_core` task (`0x1e48ba2`) via
  `task_create` wrapper `0x1e47f4e`; task config table `0x1e26534`.
  GameSir pad init/JOYPADTASK creation is in the `dongle` application state
  machine `0x1e0baa4` (ops table `0x1e26524`), and `joypadtask` entry is
  `0x1e17360` (message dispatch at `0x1e19756`).

## Next analysis steps

- Obtain/install JieLi pi32v2 toolchain and create ELF from `app.bin` at
  `0x1E000C0`:
  `mkelf.py app.bin app.elf 0x1E000C0`; `objdump -d --triple=pi32v2`.
- Match against built `fw-AC63_BT_SDK` (`sdk.elf`) to name OS/BT/HID functions
  and isolate GameSir code (mode table, HID descriptor selection, key
  remapping engine, 24G link, flash store).
- Locate `JOYPADTASK`/mode switch code and the HID descriptor table to map
  which descriptor belongs to which mode/identity; verify the 0x6700 path and
  the config protocol (`0x3c`/`0x05` etc).
- Find existing bootloader entry (`0F 17 55 88` family command? verify on G7
  Pro) and backup path before any writes.
