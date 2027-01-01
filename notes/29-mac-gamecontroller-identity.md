# 29 — macOS GameController: posing as a supported controller over Bluetooth

Goal (2026-12-31): WoW and other Mac apps see the G7 Pro as a native game controller over
Bluetooth, keyboard and mouse stay in the same device, and the 4 extra buttons (L4, R4, L5, R5)
are native gamepad buttons if possible.

## How macOS decides (read from this Mac, macOS 27.2)

- Apple's GameController framework only presents controllers it knows. Two lists:
  - `AppleGameControllerPersonality.kext` Info.plist: built-in drivers matched on the HID
    interface by VID/PID only (no transport key): Xbox 360/One/Series/Elite V2/Adaptive,
    DualShock 4, DualSense (+Edge), Switch Pro/Joy-Con/N64/SNES, Luna, Steam Controller 2.
    Xbox Elite V2 = `045e` with PIDs 0x0B02, 0x0B05, 0x0B22, 0x0B3C (`GameControllerCategory`
    `xbox`).
  - Downloadable database `/System/Library/AssetsV2/com_apple_MobileAsset_GameController_DB1/
    <hash>.asset/AssetData/GameControllers-Custom.bundle`: `Info.plist` `Devices` (61 entries,
    `IOPropertyMatch` VID/PID, sometimes `VersionNumber`/`Transport`) → `Personalities/<vendor>/
    <model>/*.plist`. A matched device gets the "Generic Controller Device" personality:
    `AppleGCHIDUserEventDriver` on the `IOHIDInterface` (probe score 1301), when gamecontrollerd
    sets `GameControllerCategory = dynamic` and `GameControllerSupportedHIDDevice = true` on the
    `IOHIDDevice`.
- Personality format: `Model.Driver.Elements` = identifier + predicate on HID usages
  (`UsagePage == 9 AND Usage == 3`) or on ordinal (`UsageType == 1 AND UsageTypeIndex == 2`;
  type 1 buttons, 2 axes, 3 hats); `Driver.Input.GamepadEventFields` = extended-gamepad field
  index ← element (Interpolate between the element's own Min/Max, `SDLHatFunction` for the
  hat); `PhysicalInput.Elements` = the names apps see (`Aliases`, `LocalizedNameKey`, symbol).
  `Model.ProductCategory` is `GCController.productCategory`.

## Candidates with 4 extra buttons

| profile | match | category | extras (aliases) | how buttons match |
|---|---|---|---|---|
| SteelSeries Vizier (`com.SteelSeries.Vizier.White.Bluetooth`) | `0111:1444` (Black `0111:143c`) | Xbox One | Back Right Button 0/1, Back Left Button 0/1 (shown M1–M4) | HID usage: A 1, B 2, p1 3, X 4, Y 5, p2 6, LB 7, RB 8, p3 9, p4 10, View 11, Menu 12, Home 13, LS 14, RS 15; LT Sim 0xC5 Brake, RT Sim 0xC4 Accelerator; Share Consumer 0xB2; sticks = axes 0–3; D-pad = hat 0 |
| 8BitDo Ultimate 3E (`com.8BitDo.Ultimate3E.Bluetooth`) | `2dc8:202f`, version 256 | HID | Back Left/Right Button 0, Left/Right Bumper (L4/R4) | button ordinals 0–17, triggers = axes 4 (RT) and 5 (LT) |
| Flydigi Vader 2 Pro (mobile BT) | `07d7:0040` v257 | – | 4 back buttons | – |

All three match on IDs only, so Bluetooth Classic is fine.

## What WoW and Moonlight read

- WoW (`_forever_`) and Moonlight's `libSDL3.dylib` both import `GCInputXboxPaddleOne..Four`
  only (no `GCInputBackLeftButton`/`GCInputLeftBumper`), and both contain `productCategory` and
  the `Xbox One` string. WoW has bindings `PADPADDLE1..4` and embeds SDL (HIDAPI, "MFi Gamepad").
- Runtime strings (`probes`, 2026-12-31): `GCInputXboxPaddleOne` = "Paddle 1" … "Paddle 4";
  `GCInputBackLeftButton(0)` = "Back Left Button 0"; `GCInputLeftBumper` = "Left Bumper".
- So the Vizier/3E extras reach WoW/Moonlight only if macOS also lists them as "Paddle N"
  (HYPOTHESES #45, live test). The built-in Elite V2 is where the "Paddle N" names come from.

## Firmware switch

CDC `bt id [gamesir|vizier|3e]` (`g7_bt.c` `g7_bt_idents`, `.g7_noinit` `bt_id` in
`app_main.c`): Device ID record VID source/VID/PID/version for the next BT start. Survives soft
and WDT resets; a power-off or a reflash returns to `gamesir`. The BT name stays "GameSir G7 Pro".
The host caches the record at pairing: remove the device on the Mac and pair again after a change
(`blueutil --unpair`, `--pair` (fails with 0x02 or 0x04, that is fine), `--connect`).

`vizier` also switches the SDP report map to `g7_hid_desc_bt_xb` (110 B, gamepad only, Vizier
usages, `include/g7_hid.h`) and the BT gamepad report to `g7_hid_gamepad_report_xb` (same 11
bytes). Only toward BT hosts: over the USB cable, or with the switch on the dongle side, reports
keep the G7 layout (`g7_bt_report_xb()`, `g_rpt_xb` in `app_main.c`). Extras: R4 → p1 (M1),
R5 → p2 (M3), L4 → p3 (M2), L5 → p4 (M4); M → button 16 (no Vizier slot).

## Probe

`probes/gc_probe.m` (build line in the header): IOKit view (IDs, transport, GameController*
properties, driver classes per HID interface, no addresses) and GameController view (category,
class, every button with aliases, Paddle 1–4 present?); `watch <s>` prints presses. GameController
gives input only to the active app: the probe runs as an accessory app and activates itself
(a plain command-line process got no input). CDC `hidtest 1` presses A for a moment from inside
the firmware, so the path can be checked without anyone at the controller.

## Live result, 2026-12-31 (HYPOTHESES #45)

- `bt id vizier` + re-pair: macOS matched the ID (`GameControllerCategory dynamic`) and put
  `AppleGCHIDUserEventDriver` on the HID interface **instead of `IOHIDEventDriver`**. The gyro
  mouse stopped moving the cursor. **With a recognised ID, keyboard and mouse on the same BT
  link are gone**: the gamepad driver (WindowServer `GenericGamepadHIDServicePlugin`) makes
  gamepad events only.
- With our usual descriptor (mouse first, triggers on Z/Rz, no Consumer 0xB2) gamecontrollerd
  logged `Failed to retrieve device model` and GameController listed nothing: every element of
  the personality must be found.
- With `g7_hid_desc_bt_xb`: listed as productCategory `Xbox One`, `GCExtendedGamepad` (not
  `GCXboxGamepad`), 31 buttons. Press test: A B X Y LB RB LT RT, D-pad, both sticks (directions
  right), stick clicks, View, Menu, Share all correct; L5 = "M4 Button | Back Left Button 1",
  R5 = "M3 Button | Back Right Button 1". Home did not reach the app (macOS keeps it as a
  system gesture by default). M has no slot.
- **No "Paddle N" names**: WoW and Moonlight's SDL3 ignore the extras. No personality in the
  custom database mentions Paddle.
- Only the built-in Xbox path names Paddle 1–4: kext personality "Xbox Elite V2 Controller"
  (`045e`, PIDs 0x0B02/0x0B05/0x0B22/0x0B3C, category `xbox`) → WindowServer
  `/System/Library/HIDPlugins/ServicePlugins/XboxGamepadHIDServicePlugin.plugin`, class
  `XboxEliteV2GamepadHIDServicePlugin`. It parses raw input reports at fixed offsets ("Payload
  for input report … less than the minimum expected length"), so posing as an Elite means
  copying the Elite V2 Bluetooth report byte for byte (not yet reverse engineered; the plugin is
  a normal file, not in the shared cache).
- Unrelated to the G7: a `GamePad-1` HID device `045e:028e` (no transport) also showed up in
  the IOKit list.

## Consequence for the plan

"One Bluetooth device with gamepad + keyboard + mouse" and "macOS sees a native controller"
exclude each other on a Mac. Ways out (user choice pending): keyboard/mouse as a second
Bluetooth device (BLE HID from the same controller), a small Mac helper that turns vendor
reports into keyboard/mouse events, or keep the GameSir ID (everything works, no native
controller for WoW).

## Plan 1 test: gamepad over BLE next to Classic (G7_BLE=1 build), 2026-12-31

Build `make G7_BLE=1` (`G7_BLE=1 scripts/g7.sh dev-cycle`); the normal image (`G7_BLE=0`) is
unchanged (221,244 B text, same as before). Code: `src/sdk_bt/g7_ble_hogp.c` (the SDK's
`apps/hid/modules/bt/ble_hogp.c`, patched), the `#if G7_BLE` block in `src/sdk_bt/g7_bt.c`,
`include/g7_ble.h`. BLE test build: 273 KB text, +71 KB bss (+1.9 KB over normal).

Bring-up fixes needed:
- `config_stack_modules` must include `BT_BTSTACK_LE` (`g7_profile_config.c`). Without it the
  library's `btstack_bredr_le_init()` skips the LE run loop and `ble_profile_init()`, the GATT
  server stays `BLE_ST_NULL` and `ble start` silently does nothing.
- With the LE host stack linked, LTO lays out btstack `.data` differently: `hid` sits 0x74 (not
  0x60) before `hid_interrupt_callback` (`G7_LIB_HID_CB_OFF`, checked post-link).
- `GATT_COMM_EVENT_ENCRYPTION_CHANGE` byte 2 is the HCI status (0 = encrypted).
- Pairing is RAM-only (syscfg wrapper): every reflash loses the LE key. The Mac then reconnects,
  fails encryption and drops (reason 0x13); the user must *Forget This Device* and *Connect*
  again in System Settings (`blueutil --unpair` cannot remove LE pairings).

Console (`ble`): `start`, `stop`, status, `bench 0|1` (numbered gamepad report every app tick),
`cbench 0|1` (numbered zero-motion Classic mouse report every tick, sequence in the pad byte),
`conn a b c d` (live parameter request), `table a b c d` (first connect-time request),
`appear <hex>` (GAP Appearance). Mac probes: `probes/ble_scan.m` (CoreBluetooth scan, names
only), `probes/hid_rate.m` (IOHIDManager arrival gaps and sequence losses per transport).

Results (Mac, macOS 27.2, AirPods also connected):
- Classic (`GameSir G7 Pro` 3537:1022, AppleUserHIDEventService, keyboard/mouse native) and LE
  (`G7 Pro LE`, Vizier PnP 0111:1444, xb descriptor) are connected **at the same time**. The LE
  gamepad binds AppleGCHIDUserEventDriver; GameController lists it as an Xbox One-category
  `GCExtendedGamepad`.
- **GAP Appearance decides the interval** (HYPOTHESES #46, user's idea): Gamepad 0x03C4 -> the
  Mac picks 15 ms, latency 22, rejects 11.25..26.25 and 11.25..11.25, accepts 15..15; Mouse
  0x03C2 -> the Mac itself picks **7.5 ms, latency 44**. A peripheral request only makes it
  worse (11.25..26.25 was "accepted" as 26.25 ms until the Mac went back to 7.5 ms). Live
  requests below 15 ms get no answer at all with the gamepad Appearance; 30 ms and 15 ms are
  accepted at once. QA1931 (2017) documents only the 11.25 ms HID floor.
- No report lost in any run (sequence numbers, 789-1044 reports per run).
- LE bench, 15 ms: 66/s, one report per connection event, gaps p50 15.0 / p99 17 / max 45 ms.
  LE bench, 7.5 ms: 66.7/s, gaps p50 15 / p90 23 / p99 30 / max 36.5 ms.
- Classic bench alone: ~68-70/s, gaps p50 13-15 / p90 21-37 / p99 47-48 / max 62-65 ms, the same
  with LE connected-idle and with LE off: **the LE link does not degrade Classic.**
- Both benches at once: both 52.6/s, LE p99 45 ms, Classic p99 66 ms.
- **The limit is the app loop, not the radio**: every run's report rate equals the app loop rate
  (66-78 loops/s, 53/s with both benches), not 100/s. Loop work per pass is mostly 4-8 ms, and
  passes over 10 ms miss the OS tick (20 ms period). A `ble_hid_data_send` costs ~1.3 ms idle and
  ~2.65 ms per call at 7.5 ms under load; `edr_hid_data_send` ~0.15-0.2 ms.

App loop profile (CDC `ble`, section timers in `app_main.c`, 1 ms clock, averages over 2,635
idle passes, 2026-12-31): trigger ADC **1.84 ms** (2 triggers x (1 discard + 8) conversions
of ~100 us, `G7_TRIG_BURST`), IMU 0.81, engine 0.66, send block 0.50, keys 0.13, sticks 0.12,
LEDs 0.06 ms: ~4.1 ms per pass. The loop then waits for the next 10 ms OS tick
(`os_time_dly(1)`); a pass that runs past the tick waits a whole extra tick, so LE sends
(1.3-2.65 ms each, blocking) plus BT-task preemption turn 10 ms periods into 20 ms ones.
