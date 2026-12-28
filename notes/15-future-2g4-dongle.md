# 15 — Backlog: 2.4 GHz / custom dongle path (FAR FUTURE, NO ACTION NOW)

Status: **BACKLOG — do not start, design, or implement yet.**
Recorded 2026-12-21 from a side-chat research pass (notes/SDK only; no code or
firmware changes). This is a placeholder so the option is not lost.

Revisit only after the core controller firmware is complete and validated on
hosts: sticks, triggers, buttons, remapping/profiles, IMU, rumble/LEDs,
power/idle management, BT autostart, Windows + macOS validation, iOS check.
Until then, native-BT HID stays the primary path.

## Latency target / current understanding

- User accepts up to 30 ms input latency, prefers 15 / 11.25 ms.
- Apple BLE HOGP: 11.25 ms HID exception ("may be accepted"), 15 ms typical,
  can rise to 30 ms (coexistence / Low Power Mode / multiple peripherals).
  Requires bonded HOGP (`0x1812`) and an L2CAP connection-parameter update
  request after service discovery + encryption; PPCP is ignored. Apple's
  validation: `Interval Max × (Latency + 1) ≤ 2 s` (or 6 s newer),
  `Supervision Timeout > 3×`, latency ≤ 30.
- M2 Pro Mac (Mac14,10) has BCM_4388 (BT 5.3-class); BT version is not the
  latency lever — the host OS picks/enforces connection timing.
- USB direct or via a dongle: full-speed USB 1 ms frames + `bInterval=1` host
  polling → theoretical ~1.5–2 ms device-to-host floor (0–1 ms USB wait
  + 0–1 ms sample quantization); dongle USB descriptors already contain
  `bInterval=1` interrupt IN endpoints.
- Stock GameSir 2.4G radio schedule is **unmeasured**. Do not claim 1000 Hz
  end-to-end until captured. Profile report-rate field `+0x30`:
  `0/1/2` = 250/500/1000 Hz (250 inferred; 500/1000 confirmed by host capture;
  default 500).

## Three paths to evaluate later

1. **Stock dongle compatibility** — make our pad firmware associate with the
   stock GameSir 2.4G dongle.
   - Stock strings point to the connected BLE-based 2.4G variant, not the
     connectionless beacon mode: `power on set bt 24g mode`,
     `bt 24g start l2cap connect`, `read flash host 2.4G addr`,
     `dongle rx xbox device id ok`, `DONGLE_IS_MASTER/SLAVE`, plus 24G
     carrier state machine / sleep strings.
   - Likely: private 32-bit advertising code (`rf_set_adv_24g_hackable_coded` /
     `rf_set_scan_24g_hackable_coded` equivalent) derived from flash pairing
     data, then a real BLE connection (GATT/L2CAP) carrying GameSir's format;
     dongle checks device ID.
   - Dongle enumerates on Windows as `VID_3537 PID_6701` (bcdDevice 1.57)
     composite HID: gamepad + keyboard + mouse + consumer + vendor config.
   - Needs: where the pad's 2.4G code lives in flash/EEPROM and whether it is
     readable; dongle GATT profile / report framing / device-ID check; whether
     the stock dongle accepts our pad's HID reports and what descriptor/mode
     (`0x6701`) it requires.

2. **Custom dongle firmware on the BR23 dongle hardware** (AC695X, 512 KB
   flash; own image, loader and backup — **never cross-flash controller and
   dongle firmware**).
   - JieLi SDK has `nonconn_24g` and `conn_24g` examples under
     `third_party/fw-AC63_BT_SDK/apps/spp_and_le/examples/`.
   - Non-connection mode: `rf_set_24g_hackable_coded(code)`,
     `ble_rf_vendor_fixed_channel(ch, pktcnt)`, standard BLE ADV/SCAN_RSP
     PDUs, ≤60 B split across two PDUs, example interval 20 ms (≤50 Hz) —
     not suitable for 1 kHz HID.
   - Connected mode ("基于BLE的2.4g"): custom add/scan code, then real BLE
     connection with GATT writes; PHY selectable 1M / 2M / LE Coded S2 / S8;
     `CONFIG_BLE_HIGH_SPEED` enables DLE + 2M (`acl_packet_length` 251),
     useful for multi-report bursts per connection event.
   - USB side: HID IN endpoints with `bInterval=1` → 1 kHz host polling;
     composite XInput/HID layout as needed.
   - Gives us full control of link timing (not bound by Apple's HOGP policy)
     and matches the user's fallback preference (custom dongle accepted).

3. **Stay native Bluetooth (input only)** — Classic BT HID (current path,
   macOS shows `HID ACL`) or BLE HOGP.
   - Current custom firmware uses EDR HID, sends changed reports from the
     10 ms `app_core` tick → ≤100 Hz cadence; far from transport floor.
   - BLE HOGP: 11.25–15 ms typical on Apple (30 ms possible).
   - No dongle, no USB requirement; simplest deployment.

## Audio — explicitly OUT OF SCOPE for now

Revisit much later only if headset audio becomes a requirement. Do **not**
implement SBC/UAC/AEC/jack-detect/volume in custom firmware now.

- Stock supports 3.5 mm audio only over **wired USB and 2.4G**, not Bluetooth
  (GameSir FAQ; controller and dongle both carry the audio stack).
- Pad: ADC mic → SBC/mSBC/G726 encode (+ AEC, `audio_enc`/`mic_src`) → 2.4G;
  2.4G → SBC decode (`audio_sbc_dec_open`, `sbc_dec_start`) → DAC → 3.5 mm
  jack; `HeadsetInsert`/`HeadsetRemove`; UAC descriptors also exist for the
  controller's wired USB path.
- Dongle: USB Audio Class (UAC) composite speaker + mic streams next to HID
  (`speaker stream interface num`, `mic stream interface num`), SBC
  encode/decode (`SBCMicDataBuf`, `read mic sbc fail`), audio frames tagged
  `0xF0` with CRC (`rx f0 with audio crc err`), jitter/rate adaptation
  (`AudioSbcBufLenControl`, `adjust small/large sbc len immediately`,
  `bt_uac_dec->audio_new_rate`). Xbox/GIP mode exposes a GIP headset
  (`Windows.Xbox.Input.Headset`).
- Why not Bluetooth: BT mode is HID-only (no A2DP/HFP/LE Audio profiles);
  A2DP/HFP would share the HID radio with OS-controlled scheduling and large
  playout buffers; the dongle path lets GameSir own both link ends and present
  standard USB classes driver-free.
- Audio shares the 2.4G airtime and pad MCU with HID (stock task priorities:
  `audio_dec` 6 > `keyscantask` 4 > `joypadtask` 3; `audio_enc`/`mic_src`/
  `usb_audio` 4; `aec` 2) and adds SBC framing + jitter buffers → audio delay
  is expected/tens of ms; input impact is a contention risk to measure.
  Another reason to defer.

## Open questions for when this is picked up

- Stock 24G link PHY and connection interval: standard BLE ≥7.5 ms, or a
  tighter vendor schedule between two JieLi ends?
- Where does the pad's 2.4G pairing code come from (flash/EEPROM/VM), and is
  it readable from our firmware?
- Dongle GATT profile, report framing, device-ID check, exact return traffic;
  active USB endpoint `bInterval`s per mode (`0x6701` etc.).
- Does the stock dongle accept a custom pad, or does it require GameSir's HID
  mode/descriptor set?
- Measure real input latency with timestamped HID capture on Mac
  (`IOHIDManager`) or `cpc` (usbmon/Wireshark) + GPIO/ADC timestamps on the
  pad; compare stock 2.4G vs wired vs BT.

## References

- `notes/03-dongle-firmware-v157.md` — dongle identities, `0x6701` composite,
  audio strings.
- `notes/07-stock-firmware-re-map.md` §4.11 — 2.4G strings / carrier state
  machine; open question on controller 24G path.
- `notes/10-opensir-cross-check.md` — report-rate field `+0x30`.
- `notes/11-stage2-bt-target-plan.md` — BT target plan / current BT stack.
- `third_party/fw-AC63_BT_SDK/apps/spp_and_le/examples/{nonconn_24g,conn_24g}`;
  `include_lib/btctrler/btcontroller_modules.h`
  (`rf_set_*_24g_hackable_coded`, `ble_rf_vendor_fixed_channel`).
