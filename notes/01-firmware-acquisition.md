# Firmware acquisition & unpacking (G7 Pro + dongle)

## Sources tried

1. **GameSir Nexus 2.6.7.0 MSIX already installed on `cpc`** — jackpot.
   Package: `GuangzhouChickenRunNetwor.16460D2A87234_2.6.7.0_x64__0zmrycy25r4k8`
   in `C:\Program Files\WindowsApps\`. Readable as the normal user. Copied:
   - `HJC.GameSir.Nexus2_0.dll` (77,817,856 B, sha256
     `a0fa8604c8b947964b0b2d90c7aa225f6b00684463ab6089bf05afcbbbdf2b81`)
   - `FirmwarePackages/JL_Upgrade_Gip.dll` (119,808 B, sha256
     `48385268c56638d953b60796ad76d950f6f1c104b1450fd48f42d0911af8ce37`)
   - `D4XGaming.Devices.dll`, `AppxManifest.xml`.
2. **Official G7 Pro Tri-Mode 2.07 Flash Tool** (downloaded from GameSir
   tutorial CDN; `G7_Pro_Tri-Mode_2.07_Flash_Tool_-_PID_Protected.exe`,
   8,388,816 B, sha256 `8aab9805...ef6e2`). UPX-packed Qt app; `upx -d`
   gives `tool.unpacked.exe` (sha256 `01fcf36e...d0bb`). It is JieLi's
   *Firmware Upgrade Utility 1.4.47* with a PID whitelist, talking to
   `https://fmup.jieliapp.com` with an API key; it downloads firmware rather
   than embedding it. Not needed because Nexus had the binaries, but useful
   reference for PID whitelist / flashing protocol.
3. **FCC filings** (`2AF9S-G7PRO`, `2AF9S-G7PRODONGLE`): 403 from
   fccid.io/fcc.report without a browser; not needed for firmware.

## Carving Nexus resources

`probes/carve_nexus.py` (port of `idiazraz/opensir` `nexus.rs`, itself
credited to `xsyetopz/gamesir-fw`) finds the `HJC.GameSir.Nexus2_0.` resource
entries in the DLL, locates the resource data base at `0x512909` (JSON device
list `unsupported_devices.json`), and writes all 38 `.ufw`/`.json` resources.

```sh
python3 probes/carve_nexus.py \
  binaries/g7pro-official/nexus-2.6.7/HJC.GameSir.Nexus2_0.dll \
  binaries/g7pro-official/nexus-2.6.7/carved
```

G7 Pro resources in Nexus 2.6.7.0:

| Edition | Controller (DV) .ufw | Dongle (DG) .ufw |
|---|---|---|
| **PCWireless (stock)** | `JS_3103_DV_V255_Key` / `_No_Key` (1,953,952 B) | `JS_3103_DG_V157_Key` / `_915Key` / `_No_Key` (1,272,992 B) |
| Wuchang (WFF) | `JS_3103_U_DV_V544_*` | `JS_3103_U_DG_V521_*` |
| ZZZ | `JS_3103_U_DV_V639_*` | `JS_3103_U_DG_V615_*` |

- `_No_Key`: header/chip key `0xFFFF`; `_Key`/`_915Key`: vendor chip-key
  variants. Controller V255 Key = chipkey `0x4317`; dongle V157 Key = `0x86E1`,
  915Key = `0x4317` (matches OpenSir's note that newer dongle batches use
  `0x86E1`).
- Current dongle reports `bcdDevice = 0x0157` → **DG V1.57 matches live unit**.
  Controller bundled is **DV V2.55**; live controller version not yet
  queried.
- `_Key` files with different chipkeys carry identical app content except
  `isd_config.ini` encryption; `_No_Key` should match too (not byte-diffed yet).

## `.ufw` container format (JieLi)

`probes/ufw.py` implements the documented format:
- 0x40-byte header + `count` × 0x50-byte entry table, both ENC-scrambled
  with header key (`0xFFFF` for `.ufw`). Header has CRC16-XMODEM at 0, list
  CRC at 2, total size at 4, count at 8, chip name at 0x10 (`AC695X`).
- Entry table entries: kind, index, CRC16, offset, size, padded, 0x40-byte
  name. Kinds `0x00,0x20,0x21,0x22,0x23,0x24` are raw flash images;
  `0x34` = `isd_config.ini` (SFC-encrypted; 32 `#` bytes leak the 16-bit chip
  key); `0xfb` = loader/script; `0x64` = `ota.bin`; `0xa1` = `blimit.bin`.

Controller DV V2.55 (Key) entries:
`flash.bin` (0x00, 432,128 B), `info.log` (0), `isd_config.ini` (0x34,
4,940 B), `ota.bin` (0x64, 215,094 B), `script.ver` (27 B,
`AC695X-v0.01-cfg_tool-v0.07`), `flash2.bin` (0x20, 434,176 B),
`flash3.bin` (0x21, 434,176 B), `flash4.bin` (0x22, 432,128 B),
`blimit.bin` (0xa1, 144 B), `tail.bin` (0xff, 64 B).

Dongle DG V1.57 (Key) adds `br23loader.bin` (0xfb, 24,576 B, sha256
`2bf56d6d4692424aa4b3be197024dccd7356e9877ba13c8428f2dcdcc640be04`) before
`flash2..4` (note the four flash images are chip-variant copies; `flash.bin`
is the working image we unpacked).

`isd_config.ini` (GBK comments, values ASCII):
- Controller: `CHIP_NAME=AC695X`, `PID=JS_3103_DV`, `VID=2.55`,
  `FLASH_SIZE=1M`, `EOFFSET=16`, `VLVD=4`, `ENTRY=0x1E000C0`,
  `CHIP_VERSION=A,B,D,E,G`, `EX_BURN_OPTIONS -> TRIPLE_UBOOT=YES`,
  `SPI=2_3_0_0`, `RESET=PB01_00_0`.
- Dongle: `CHIP_NAME=AC695X`, `PID=JS_3103_DG`, `VID=1.57`,
  `FLASH_SIZE=512K`, `EOFFSET=1`, `VLVD=7`, `ENTRY=0x1E000C0`,
  `CHIP_VERSION=A,B,D`, TRIPLE_UBOOT commented out, same SPI/RESET.

## Unpacking flash → app.bin

Each `flash*.bin` is a raw JieLi flash image starting with a JLFS header
(`f2 10 bf 1d "2.55" ... JS_3103_DV` for the controller; `9f 27 bf 1d
"1.57" ... JS_3103_DG` for the dongle). `probes/jl_flash.py` (adapted from
`muhchaudhary/c2-open-firmware` `fw-re/jl.py`+`flash.py`, Apache-2.0)
decrypts the ENC/SFC layers with the chip key.

```sh
python3 probes/jl_flash.py extracted/controller-v255/00_flash.bin extracted/controller-v255/dec
python3 probes/jl_flash.py extracted/dongle-v157/00_flash.bin extracted/dongle-v157/dec
```

Controller DV V2.55 inside `flash.bin`:
- top: `uboot.boot` (3,748 B), `isd_config.ini` (113 B), `app_dir_head`
  (4,096 B at 0x1020), `app_dir_head2` (slot B), `key_mac`.
- app area: `app_area_head` (XIP entry `0x1E000C0`), **`app.bin` 391,684 B**,
  `cfg_tool.bin` 900 B, `VM` 73,728 B, `PRCT` 970,496 B, `BTIF` 4,096 B;
  `tone` 34,672 B and `eq_cfg_hw.bin` 479 B blocks.
- Decrypted artifacts: `extracted/controller-v255/dec/` (app.bin sha256
  `aaa9b8f29fc4025f426d6acd5d813d59da7c83d45a590eadf3ffeae9edda49c9`,
  cfg_tool.bin `b4b647e9...04001`).

Dongle DG V1.57 inside `flash.bin`:
- top: `uboot.boot` (6,484 B), `isd_config.ini` (113 B), `app_dir_head`
  (6,912 B at 0x1B20), `app_dir_head2`, `key_mac`.
- app area: **`app.bin` 247,164 B**, `cfg_tool.bin` 904 B, `VM` 8,192 B,
  `PRCT` 511,744 B, `BTIF` 4,096 B; XIP entry `0x1E000C0`.
- Decrypted artifacts: `extracted/dongle-v157/dec/` (app.bin sha256
  `d48882907cc7a1f4c0bb967b64e1072b99554c0190ba6dc6f24daf5f6c6a8f80`).

## Reference tooling (external, not bundled)

- `muhchaudhary/c2-open-firmware` (Apache-2.0): same AC695X/BR23 target,
  `fw-re/` decryption & ELF/disassembly tools, `docs/firmware-design.md`,
  `docs/reverse-engineering.md`, `docs/dongle.md`, plus a full custom firmware
  build. Toolchain download script:
  `fw-re/get-toolchain.sh` (JieLi clang 4.0.1 / pi32v2, version 20260730.1).
- `idiazraz/opensir`: G7 Pro firmware manager / `.ufw` parser / rescue docs.
- `questionablesyntax/g7ctl` `PROTOCOL.md`: G7 Pro config protocol.
- `arcataroger/gamesir-g7-pro-bluetooth-for-macos`: verifies composite HID
  (consumer+gamepad+keyboard+mouse) over Bluetooth and hidden B+Xbox BT mode.
- `kagaimiq/jl-uboot-tool` + `kagaimiq/jielie`: BR23 loader/recovery
  (`br23loader.bin` supplied by dongle firmware; USB_KEY hardware recovery).
