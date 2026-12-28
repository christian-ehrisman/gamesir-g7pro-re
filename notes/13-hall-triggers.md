# 13 — Hall-effect triggers (stock behaviour + clean-room implementation)

Status 2026-12-21: implemented and verified live, both on CDC and over BT HID on macOS
(HYPOTHESES #25, #26).
- Code: `impl/g7pro-fw/src/core/g7_trigger.c` (pure pipeline, 109 host checks in
  `tests/test_trigger.c`).
- Target glue: `src/target/g7_trig_target.c` and `src/target/g7_adc.c`.
- Every physical constant used here (margins, drift handling, calibration values) is listed in
  `notes/16-physical-compensation-register.md`. Keep it current.
- Calibration (2026-12-22): hold M+View+Menu **2 s** (was 3 s). Each trigger saves on its own
  (≥800 travel, otherwise its old cal is kept). The 120 s stage timeout restarts on deeper presses
  and stick movement. The same procedure calibrates the sticks (notes/14).

## Sources

- **Manufacturer manual / FAQ** ([gamesir.com/support/manuals/gamesir-g7-pro](https://gamesir.com/support/manuals/gamesir-g7-pro),
  [G7 Pro wireless FAQ](https://gamesir.com/cs/pages/faq-questions-about-g7-pro-wireless)):
  - The triggers are hall-effect, with micro-switch "trigger stops".
  - Hair trigger toggles with **M + LT/RT held 2 s**.
  - Calibration uses **View + Menu + Xbox**:
    1. Hands off, then press A.
    2. Press LT/RT fully 3×, rotate the sticks.
    3. Press A.
  - Calibrate with the faceplate on; calibration only affects analog mode.
  - Profiles switch with M + Y/B/A/X.
- **Nexus 2.6.7** (`binaries/g7pro-official/nexus-2.6.7/HJC.GameSir.Nexus2_0.dll`, .NET AOT, so only
  strings are available): trigger settings are `beginDeadzone`, `endDeadzone`, `begin/endAntiDeadzone`,
  `curve`, `hairTrigger`, `TriggerShort`, `autoCalibration`, `IsNeedToCalibrate`,
  `Poll/QueryCalibration`, `HairTriggerParser`, `TriggerLinearParser`.
- **Stock controller v2.55** (vendor `app.dis`; addresses are VA): see below.

## Hardware (measured live, CDC `trig probe`)

| | ADC | rest raw | full raw |
|---|---|---|---|
| LT | ch6 **PB3** | 507 → 524 | 988 |
| RT | ch9 **PB10** | 502 → 521 | 1006 |

- **Raw rises when the trigger is pressed.** The stock transform `((raw<<2)^0xffc) = 4092-4*raw` makes
  the processed value fall instead.
- **PA6 is not needed.** Stock logs "open pedestal power" (`0x1e0827c`) and drives PA6 high at boot,
  but the readings are identical with PA6 low or high. (PA6 powers the hjc723 stick chip:
  notes/14-sticks.md.)
- **Common-mode drift.** Both rest values rose by about 17–19 raw between boots and stayed there. In
  the transformed domain that is ≈ 70–76 counts, nearly the whole ≈ 80-count margin the factory
  calibration leaves.
- **ADC (polled).**
  - Registers: `JL_ADC` CON `0x1e3100`, RES `+4`.
  - CON is set to `ch<<8 | 0x0E`; then write BIT4 (enable) and BIT6 (kick), poll BIT7, clear with BIT6.
  - Start delay CON[15:12]: 0xF takes 556 µs per conversion, 0 takes 59 µs. Both read the same, so 0
    is used.
- **Trigger stops** are key1 bits 29 (PR1) / 30 (PB9). Idle `keys` scan = 0.
- **Keys:** M is key1 bit 22. The "download"/Share button is bit 21; View is bit 19, Menu bit 20,
  Home bit 18.

## Stock pipeline (v2.55), per scan

1. **`0x1e16d6c`:** reads ADC slots 0/1, transforms them, then filters with `0x1e167b4` (state
   `0xf980+0xffe` LT, `+0xfc0` RT, 62 B).
2. **Filter `0x1e167b4`, fully decoded.** Vendor `#` marks a bundle with the next instruction, which
   reads the *old* register values. Field offsets are from the state base T:
   - **Averaging:** 8-sample history (`h[T+46..60]`), mean = `sum>>3`, stored at `h[T+44]` only when
     it changes by more than 3. The first 8 calls return 0.
   - **Calibration fields:** `b[T+0]` cal-valid, `h[T+2]` init flag, `h[T+4]` **rest**, `h[T+6]`
     **full**, `h[T+8]` drift reference, `h[T+26]` drift counter.
   - **Margins** (init `0x1e00964`): `h[T+28]=16` rest margin, `h[T+30]=144` full margin,
     `h[T+32]=512` default span, `h[T+38]/[T+40]` override (marker `0x56`, default 1792).
   - **Uncalibrated** (`b[T+0]==0`):
     - First value: rest = v−16, full = v−512.
     - Full extends to the deepest press (`h[T+6]=v`).
     - Rest rebases upward (span kept) after 51 consecutive samples above the drift reference.
   - **Calibrated:** rest and full are fixed. The only drift tolerance is the margins plus the
     curve deadzone.
   - **Linearisation (soft-float, segments `0x1e168e6..0x1e16b58`):** d = span − 144 − 16.
     - Breakpoints sit at rest − d·{0.04, 0.16, 0.36, 0.64}, then full + 144.
     - Each segment covers 204.6 of the 0..1023 output.
     - That is a **square-root law** (out ≈ √travel), compensating the hall field's nonlinearity.
     - It is very steep near rest: about 3.6 output per transformed count at the factory
       calibration.
   - One-shot rest re-zero flag `b[S+0x269c]`, RT state only.
3. **Curve `0x1e16b6e`** (profile descriptors `+0xcc` LT, `+0xe8` RT, 28 B), with stock defaults:
   - `[2]=1` enable.
   - `[3]=5` / `[4]=95`: start/end deadzone % (Nexus begin/endDeadzone).
   - `[5]=0` / `[6]=100`: output range % (anti-deadzone / outputTriggerRange).
   - `[12]=1`: hair mode. Bit 7 = hair trigger on, which also disables the 5-node curve.
   - `[13]=10`: hair press %.
   - `[14]=90`: 100 − hair release %.
   - `[15]`: curve enable; `[18..27]`: 5 nodes.
4. **Hair trigger** (block `0x1e59090`; engine `0x1e11c3c`; per-trigger state `0xF304` / `0xF31C`):
   - Active when desc[12] < 0 (signed, i.e. bit 7 set) **and** the trigger stop is not engaged
     (`b[S+0x5f8/0x5fc]`).
   - Thresholds: press = desc13·1023/100 (10 if 0); release = desc14·1023/100 (1012 if 100).
   - **Mode 1, dynamic (rapid trigger):** press once the value rises `press` above the lowest point;
     release once it falls 1023−`release` below the highest point.
   - **Mode 2, static:** press at ≥ release, let go at ≤ press, with arming hysteresis.
   - Output is 0 or 1023.
5. **Output:** any nonzero output sets key1 bit 12 (LT) / 13 (RT). Trigger stops (bits 29/30) force
   1023. The report builder scales by 255/1023.
6. **Factory calibration storage (EEPROM 24C64).** Load `0x1e0ce56`, save `0x1e0054c` / `0x1e02a80`.
   - **0x1740 (LT) and 0x1760 (RT):** 6 bytes each, BE rest, BE full, sentinel `a6 6a`.
     - This unit: LT `07c0 0184` (1984/388), RT `07c9 01f1` (1993/497).
   - **0x1700 / 0x1720:** 30-byte stick calibration records.
7. **Correction.** `0x1e16ebc` is **not** trigger calibration. It is the rumble/trigger-motor state
   machine (profile intensity bytes `+0x200..0x203`, thresholds 7000/9500/…).

## Our implementation (differences from stock in bold)

- **Sampling:**
  - **8-conversion burst per trigger per 10 ms tick** (about 0.5 ms each), so the stock 8-sample
    mean costs no latency.
  - The stock >3 hysteresis and 8-tick warm-up are kept.
- **Calibration source priority:**
  1. Our record at EEPROM **0x1F80** (`'G','T'`, ver 1, flags, LE rest/full ×2, CRC16 @30).
  2. Stock factory record 0x1740/0x1760 (read-only).
  3. Runtime learning, as stock does when uncalibrated (default span 512, extended by the deepest
     press).
- **Rest is tracked live:**
  - It starts at the value read at boot, with a **32-count deadband** below it.
  - If a trigger is pressed at boot, the stored rest is used until it is released.
  - **Released-further tracking** applies to every calibration source (10 ticks), not only the
    uncalibrated path.
- **Common-mode drift re-zero (ours):**
  - Condition: both triggers sit 4–200 counts below rest, by amounts within 28 counts of each
    other, and both stay still (±8) for 2 s.
  - Then both rests re-zero, because that is a supply or temperature offset.
  - Two triggers held by different amounts are never re-zeroed by this rule.
- **Single-trigger drift re-zero (ours, 2026-12-26):**
  - Seen live: LT read raw 505 at power-up and became the tracked rest. After every full pull or
    flick it came back to raw 523/524 and stayed (its calibrated rest, 2000). RT had not moved. LT
    sent hid 18 of 255 with no finger on it, through the steep start of the square-root curve.
  - Rule: one trigger sits 33–96 counts (8–24 raw) below its tracked rest and stays still (±8) for
    5 s. Then its rest re-zeroes.
  - Never deeper than 96 below the calibrated rest, so slow steps cannot ratchet the rest inward.
  - A lighter hold that moves, or any hold deeper than 24 raw, is left alone (`test_trigger`).
  - Flashed 2026-12-26: slot `0e37827d…cde0`, dev-cycle read-back OK. After the reboot LT rested at
    raw 524 with rest 2000, so hid 0 and the rule had nothing to do. The live drift case has not
    recurred yet: watch `rezero=` in CDC `trig`.
- **Curve, hair trigger and trigger stops** follow stock exactly. **Mode 1 returns 1023 on the frame it
  detects a press** (stock reports 0 for one more frame).
- **Hair trigger toggle:** M + LT/RT held 2 s (≥ 90% travel or the trigger stop). It persists in the
  0x1F80 flags. CDC: `trig hair l|r [0|1]`.
- **Calibration:**
  - On the controller: **M + View + Menu held 2 s**, then hands off and press A, then press both
    triggers fully, then press A.
  - **Stock uses View + Menu + Xbox, but Home + Menu is our frozen UBOOT recovery combo.**
  - Saves to 0x1F80 only when each trigger travelled at least 800 counts.
  - The 120 s timeout restarts on every deeper press.
  - CDC: `trig cal [next|abort|clear]` (`clear` returns to the factory/auto calibration).
  - During calibration HID lt/rt = 0. The PLED blinks fast, but **no visible LED is driven yet**: the
    user has never seen PLED activity, and the logo RGB on SPI1 is not brought up.
- **CDC:**
  - `trig` (status, 2 lines per trigger).
  - `trig probe [pa6 0|1]` (direct ADC of all slot pins).
  - `trig bench`.
- **Emu:**
  - pi32emu has no ADC. Reads fail fast after 8 timeouts (`g7_adc_dead`).
  - The trigger glue is `noinline`, because pi32emu has no p-code for a large `[sp+imm]` store in
    app_core.
  - The emu key1 default is now `0x116BCFFF` (trigger stops clear).

## Open / later

- Profile-specific trigger descriptors (M + Y/B/A/X profiles) and Nexus-style settings over USB/BT
  are not wired; only the stock default descriptor plus hair flags are used.
- Stick calibration (0x1700/0x1720) belongs with the stick work. The M+View+Menu procedure should
  extend to sticks when they land.
- Visible LED feedback (logo RGB).
- Trigger rumble motors (MCPWM ch2/ch4, `0x1e16ebc`).
