# 16 — Physical-compensation register (read before touching inputs)

**Purpose.** Every number in the custom firmware that exists because of *physical reality* is listed
here: measured values, sensor quirks, mechanical behaviour, timing tolerances, human-factor thresholds,
and calibration data. Use it when something "feels off", after a hardware change (new stick module,
faceplate, temperature, battery wear), or before changing any of these values.

Rules:
- Add a row whenever you add or change such a value: what it is, where it lives, the measured basis,
  and what would make it wrong.
- "Measured" means on *this* unit (G7 Pro, controller fw slot B), unless noted. A different unit may
  differ: re-measure before trusting a per-unit number.
- Detail notes: triggers notes/13, sticks notes/14.

Columns: **value** · **where** · **why / basis** · **revisit if…**

## 1. Hall triggers (notes/13)

| value | where | why / basis | revisit if… |
|---|---|---|---|
| LT = ADC ch6 PB3, RT = ch9 PB10, 10-bit | `g7_trig_target.c` `G7_TRIG_ADC_*` | measured (HYPOTHESES #25) | different board revision |
| raw rest 502–524, full ~988–1015 (raw rises when pressed) | measured live; 2027-01-01 both triggers held fully read raw 1015, HID 255 (`probes/press_watch.py`) | rest drifts upward (507→524, 502→521) together on both triggers = common-mode drift | rest outside ~480–560 or a full press under ~950 |
| transform `4092 - 4*raw` (stock 12-bit inverted domain) | `g7_trigger_transform` | stock 0x1e167b4 works in this domain; all trigger constants below are in it | never (stock format) |
| ADC start delay 0 (59 µs/conv) vs SDK 0xF (556 µs) | `g7_adc_delay` | `trig bench`: identical readings | readings get noisier / step at high load |
| trigger ADC clock divider 3 (24 MHz/24 = 1 MHz, 26 µs/conv) vs SDK 6 (/96, 75 µs); battery/PMU reads keep 6 | `G7_ADC_DIV_TRIG`/`G7_ADC_HZ_TRIG` (`g7_adc.c`; `g7_adc_clock_init` derives both dividers from `clk_get("adc")` = lsb at boot), CDC `trig div`, `trig bench div` | 2027-01-01, 1000 conv per divider: at rest means identical (LT 523, RT 520) with identical spread; both held fully, div 3 within 0…+6 counts of div 6 (`probes/trig_div_fullpress.py`, notes/30). Halves the trigger scan per loop pass | rest or full readings differ between `trig div 3` and `trig div 6`, or rest noise grows; the sys/lsb clock changes from 24 MHz (the divider is relative to it) |
| 8-conversion burst mean per 10 ms tick | `G7_TRIG_BURST` | stock 8-sample mean without the latency | noise above ±3 transformed counts at rest |
| hysteresis > 3 counts | `g7_trigger_feed` (stock) | suppresses ±1 LSB flicker | jitter in HID at rest or partial press |
| REST_MARGIN 16, FULL_MARGIN 144, DEFAULT_SPAN 512 | `g7_trigger.h` (stock 0x1e00964) | stock dead zones at rest/full | full press not reaching 255, or false press |
| MIN_SPAN 600 (believable rest−full) | `g7_trigger_set_cal` | live spans are ~1900 | a worn magnet gives small travel |
| LIVE_MARGIN 32 below tracked rest, UP_MS 100 | `g7_trigger.h` (ours) | the rest only moves up after 100 ms of higher samples (was 10 samples at the 10 ms tick; time-based since 2027-01-01, notes/30) | slow creep shows as a tiny press |
| common-mode re-zero: band 200 (50 raw), match 28 (7 raw), still 8, 2000 ms | `G7_TRIG_CM_*` | both triggers drifted the same way while released → re-zero both | rezero count climbing fast, or one trigger drifts alone |
| single-trigger re-zero: still 8 (2 raw) for 5000 ms, 33–96 below the tracked rest (8–24 raw) and no more than 96 below the calibrated rest | `G7_TRIG_SOLO_*`, `solo_rezero` | 2026-12-26: LT read raw 505 at power-up, came back to 523/524 after every full pull or flick and stayed there (= its cal rest 2000); RT unmoved, so the common-mode re-zero never fired; LT sent hid 18 (7 %) with no finger on it | a deliberate light hold drops to 0 (raise SOLO_MS or lower SOLO_BAND), or a drift larger than 24 raw still shows as a press |
| square-root 5-segment linearisation, breakpoints rest−d·{.04,.16,.36,.64}, d = span−160 | `g7_trigger_linearize` (stock) | hall field vs travel is non-linear; stock curve | ramp feels front- or back-loaded |
| 5 % / 95 % dead zones, hair trigger press 10 % / release 90 % | stock profile descriptor bytes 3/4, 13/14 | stock defaults (Nexus-editable) | user preference |
| factory cal EEPROM 0x1740/0x1760 (BE rest/full, `a6 6a`): LT 1984/388, RT 1993/497 | read-only | stock factory | never written |
| **our cal (EEPROM 0x1F80, 2026-12-22 #3): LT 2000/96, RT 2012/32** (history: LT 1996/132 + RT 2008/100 on 12-21; RT 2004/148 on 12-22 #2) | `G7_TRIGREC_ADDR` | M+View+Menu sweep | after a faceplate/trigger swap, or 255 not reached |
| calibration minimum travel 800 | `G7_TRIG_CAL_MIN_TRAVEL` | rejects a sweep where the trigger was not pressed; per trigger, a missed one keeps its old cal (live-verified #32: LT untouched → `kept-old`) | |
| end-stop switches: key1 bits 29/30 | `G7_KEY1_ENDSTOP*` | force full output at the mechanical stop | |
| PA6 has **no** effect on the triggers | measured | (PA6 powers the stick chip) | |

## 2. Sticks (notes/14)

| value | where | why / basis | revisit if… |
|---|---|---|---|
| **PA6 high = stick-chip power** | `ut2_open()` | PA3 is silent without it (measured) | sleep/power-off must drop it |
| UART2 RX PA3 at **500000** (BAUD div 23 @ 48 MHz) | `g_bauds[0]` | frames lock first try; baud search kept as a fallback | the uart clock changes (handled by the clock check) |
| UART2 registers are 32-bit spaced (BAUD +8 … HRXCNT +0x28) | `UT2_*` macros | stock disasm + measured; br23.h layout is wrong | other JL parts |
| frame glitch filter: jump > 4096 held until a 2nd frame agrees within 1024 | `G7_HJC_JUMP/AGREE` | CRC8 lets ~1/256 corrupt frames through | sluggish fast flicks (raise JUMP) |
| raw is 15-bit; rest LX ~15975, LY ~16660, RX ~16860, RY ~15940 (±15 noise) | measured | | |
| travel LX 7255–26834, LY 7357–27383, RX 6184–29010, RY 4856–27267 | circle sweep | half travel 9600–12400; asymmetric per direction | |
| **raw LY falls pushing up, raw RX falls pushing right** → LY and RX negated | `g7_stick_tick` | measured; the same two axes stock inverts | a stick module rotated 90°/180° |
| core output −32767..32767 → **/16** to the core's −2048..2047 | `g7_logical_to_input` | the core (`g7_hid` `axis_center` /16) expects 12-bit; unscaled saturated past 6 % (#28) | HID axes go to 16-bit |
| boot centre learning: settle 1 s, mean 1 s, still ±300, plausible 8000–24000 | `G7_STICK_SETTLE/LEARN/STILL/LO/HI` | only used **without** a stored cal | a held stick at boot without cal |
| slow re-centre ±400 raw, ~10 s time constant, **paused while the partner axis is >400 off** | `G7_STICK_RECENTRE`, `hold_centre` | follows thermal/mechanical drift; the pause stops a held stick's sideways offset becoming the centre (seen 2026-12-22: LX c 15930→15736) | drift larger than 400 (needs recal) |
| span start 9000, margin 400 (full output 400 before the edge) | `G7_STICK_SPAN0/MARGIN` | below every measured half travel, so full output is always reachable | worn sticks with less travel |
| span learning commits after 200 ms; **L3/R3 click blocks learning for 200 ms** | `G7_STICK_COMMIT/HOLD_MS` | a click pushes the magnet past the travel (LY up to ~3500 raw) | |
| radial dead zone 1600/32767 (~5 %), rescaled, clamped to a circle | `G7_STICK_INNER` | rest noise is ±15 raw; also hides small centre errors | stick drift visible in games |
| **anti-snapback 100 ms**, triggers after > 50 % deflection; blanks the opposite side whatever its size | `G7_STICK_SNAP_MS/BIG`, `stick snap <ms>` | release overshoot measured at 10–48 % for 30–80 ms, depending on direction (LX right worst) | fast deliberate reversals feel delayed (lower it), or overshoot still visible (raise it) |
| stream stall 200 ms → outputs 0 + receiver restart; > 1 % bad frames in 1 s → restart | `g7_stick_tick` | a stale stick must never stay deflected; parser/DMA misalignment after a late IRQ (#30) | realign/stall counters non-zero in normal use |
| **stored stick cal (EEPROM 0x1FA0, 2026-12-22 #3):** LX 15923 −8583/+10475 · LY 16758 −9868/+10116 · RX 16858 −10682/+11889 · RY 15910 −13208/+11441 (run #2: LX 15933 −8333/+10204 · LY 16703 −9699/+10155 · RX 16862 −10155/+11533 · RY 15885 −10873/+11540; run #1: LX 15915 −8536/+10743 · LY 16686 −9439/+10510 · RX 16945 −10746/+12050 · RY 15864 −11070/+11355) | `G7_STKREC_ADDR` | M+View+Menu: rest mean over the stage + sweep min/max; valid spans 6000–16000 | stick replaced, or drift past ±400 (redo the combo) |
| stock stick records 0x1700/0x1720 | read-only, not used | partly decoded (notes/14) | |

## 3. Buttons, combos, human factors

| value | where | why / basis | revisit if… |
|---|---|---|---|
| key debounce: settle window 10 scans (stock 0x1e16e54) | `g7_key_debounce_step` | contact bounce; edges only after the sample is stable for the window | double presses, or missed short taps |
| **calibration combo M+View+Menu: all three down for 2 s** | `G7_TRIG_CAL_HOLD` | 3 s was missed twice live (all three held only ~2 s; M pressed last). Until 2026-12-22 a timer bug fired ~half of all combo presses instantly (notes/17) | accidental starts |
| calibration stage timeout 120 s, restarted by deeper trigger presses **and new stick extremes (≥ 256)** | `G7_TRIG_CAL_TMO`, `g7_trig_cal_touch` | an operator reading instructions mid-procedure | |
| M + LT/RT 2 s → hair trigger toggle (needs lin ≥ 900 or the end stop) | `G7_TRIG_HOLD_MS` | manufacturer doc behaviour | |
| Home+Options ~300 ms → UBOOT (runtime), boot-time combo | frozen recovery path; runtime hold `G7_COMBO_HOLD_MS` 300 + at least `G7_COMBO_MIN_SCANS` 10 scans (`g7_combo_held`, app_main.c) | recovery; was "30 scans in a row" of the 10 ms tick, time-based since 2027-01-01 so a faster loop does not shorten it (identical at 10 ms; notes/30) | never change casually |
| **firmware install confirm: View+Menu both down for 2 s, within 30 s of `ota commit`** | `OTA_CONFIRM_HOLD_MS`, `OTA_CONFIRM_WINDOW_MS` (`g7_ota_target.c`) | no host or web page can install firmware without a hand on the controller; 2 s matches the calibration combo that is reliably held live; M is left out (M+View+Menu is calibration) | accidental installs, or the window is missed in practice (2026-12-29: missed twice when the prompt came unannounced; the host now re-arms it for up to 5 min, `g7-ota.py commit --wait`; held fine when announced) |
| update data: a sector whose data stops arriving for 3 s is dropped (host resends) | `OTA_RX_TIMEOUT_MS` | USB stalls or a closed page must not leave the console swallowing lines | slow hosts time out mid-sector |
| update data flow: one console line in flight, each < 64 bytes (host waits for the device's ack) | `scripts/g7-ota.py` `line()`/`send_sector()` | measured CDC receive limits: streamed lines and any packet after a full 64-byte packet jam the double-buffered OUT endpoint (usbdiag kind 3, rxcsr 0003) | the console's USB receive path is changed |
| remap hold threshold 180 ms (tap if released earlier) | `G7_REMAP_HOLD_MS` | common gamepad-remapper default; config activators (notes/18) | holds firing when tapping fast, or holds feel slow |
| remap double-tap window 140 ms | `G7_REMAP_DBL_MS` | taps also wait this long before firing when a dbl binding exists | single taps feel laggy / doubles missed |
| resolved tap pulse 40 ms | `G7_REMAP_PULSE_MS` | ≥ 4 HID frames at 10 ms so hosts see it | host misses remapped taps |
| turbo 20 Hz (25 ms on / 25 ms off) | `G7_REMAP_TURBO_MS` | typical turbo rate; HID poll 10 ms | games drop turbo presses |
| macro steps run on the 10 ms app tick: a step shorter than 10 ms still lasts one tick; a key step/gap under 20 ms is warned by the config tool | `macro_window` (`g7_remap.c`), `SHORT_MS` (`tools/g7-config`), notes/18 | reports are sent as state: one tick's press is lost if the BT link is busy for that tick (`g7_bt_busy`), 2 ticks survive one busy tick | hosts or games miss macro presses ≥ 20 ms, or the report path gains a queue |
| remapped cursor keys: 8 counts/tick; wheel 1 notch per press | `g7_remap.c` | usable default | too slow/fast pointer |
| profile cycle (SYS 1) ring: 1–4 quarters (masks 01/03/0B/0F) | `g7_cfg_target.c` | operator confirmation | |
| **mode switch = analog ladder on PC4 (ADC chA)**: dongle/2.4 G ≈ 0, middle ≈ 508, Bluetooth ≈ 1017 (of 1023); classify <254 / 254–762 / >762, ±48 hysteresis, sampled every 50 ms (4-sample average), accepted after 4 equal samples (200 ms) | `G7_SW_*` in `include/g7_hostsel.h`, `G7_SW_EVERY` in `app_main.c`; notes/21 | three steady levels, ±1 count, live sweep dongle→middle→BT→dongle | another unit reads near a threshold, or a worn switch bounces between levels |
| BT re-page while down: a lost link (0x08 / LMP timeout 0x22 / instant passed 0x28) pages 40 ms after its Disconnection Complete; a refused page command retries every 100 ms (10 times); a page with no result after 3.6 s is cancelled; the next page 0.3 s after one ends; 8 s fallback when nothing is scheduled (a host ended the link); all for 5 min after the link drops (or boot / Home / `btconn` / switch move), then stop until Home | `G7_LOSS_PAGE_MS`, `G7_PAGE_RETRY_MS`, `G7_PAGE_RETRIES`, `G7_PAGE_STUCK_MS`, `G7_REPAGE_GAP_MS`, `G7_REPAGE_MS`, `G7_REPAGE_WINDOW_MS` in `g7_bt.c`; notes/21 | the dongle never pages and macOS rarely does; measured 2026-12-23: the SDK's page at the 0x08 event is refused (rc 3) because the link is still being torn down (Disconnection Complete follows ~6 ms later), then nothing until the 8 s fallback; 3.6 s = page timeout 2560 ms + margin; the 0.3 s gap leaves inquiry/page scan time for new pairings | dongle replug takes longer than 5 min to matter, battery drain while hosts are off, new pairing searches miss the controller, or the 40 ms page is refused too (raise it) |
| BT page timeout 2560 ms (was 8000) | `g7_edr_config.page_timeout` (ms) | one page spans both page trains vs a host scanning every 1.28 s (R1) | a host scans slower (R2) and pages keep timing out |
| BT link supervision timeout 1000 ms (was 8000) | `g7_edr_config.super_timeout` (ms) | user: stock notices a lost dongle almost instantly; 8 s felt slow. Measured 2026-12-23: each side applies its own value whichever side is master (controller 1 s, dongle still 8 s) | spurious drops in RF noise / at range |
| LED ring feedback: cal step 1 solid amber, step 2 amber spinner, result 3 white (saved) / 3 amber (kept/aborted) blinks, hair toggle = that half white/amber 600 ms | `g7_led_render`, notes/17 | operator confirmation without a computer | patterns unclear in use |

## 4. LED ring (notes/17)

| value | where | why / basis | revisit if… |
|---|---|---|---|
| 4 pixels: 0 TL, 1 TR, 2 BL, 3 BR | `G7_LED_RING` | measured one pixel at a time | another board revision |
| byte "G" = white, byte "R" = amber, byte "B" ≈ white (unused) | `G7_LED_W/A` | measured; not RGB | |
| SPI 8 MHz, 0x7C/0x60 bits, 1 MHz × 16 B reset | `g7_led_target.c` | SDK led_spi.c; stock 0xFC/0xC0 @ 6.7 MHz looked identical | flicker or wrong colours |
| default level 0x40; connected solid 1/2; not connected blink 1 s period (`G7_LED_SEARCH_MS`), pairing 250 ms (`G7_LED_PAIR_MS`), both at 1/2 | `G7_LED_BRIGHT`, `g7_led.h` | 0x30 clearly visible indoors; user rule 2026-12-26 (solid/blink/off); 4 per second reads as "fast" next to 1 per second | too bright in the dark / battery drain; pairing and reconnecting look alike |
| SPI wait bound 20000 polls, latch off after 2 timeouts | `LED_WAIT_POLLS/MAX_HANGS` | a frame takes ~0.3 ms; a dead SPI must not cost the loop. At 48 MHz (2027-01-01) 20000 polls are still ~2 ms, ~7× a frame | false timeouts at a faster sys clock |
| starts after the guard-stable mark (~3 s) | `app_main.c` | keeps early boot unchanged | |

## 4b. IMU / gyro (`src/core/g7_gyro.c`, `src/target/g7_imu_target.c`, notes/19)

| value | where | why / basis | revisit if… |
|---|---|---|---|
| IMU at I²C 0xD6, WHO 0x71; gyro 480 Hz ±2000 dps (70 mdps/LSB), accel 480 Hz ±4 g (ODR code 0x08 = 480 Hz, was mislabelled 960 until 2027-01-01) | `g7_imu_target.c` | stock v2.55 init sequence copied; FIFO fills at 476/s = 480 Hz × FREQ_FINE −4 | other sensor id in record 0x1840 |
| gyro FIFO: batched at 480 Hz (= ODR), drained every loop pass, mean rate over count × trimmed sample period (FREQ_FINE, 0.13 %/LSB); more than 50 ms queued = stalled pass, flushed | `g7_fifo_hz`, `IMU_FIFO_STALL_MS`, `imu_fifo_period` (`g7_imu_target.c`), CDC `imu fifo` | 2027-01-01: rollover burst reads work (9 words per read); rate matches the trim; replaces one instantaneous sample × pass time, which aliased and lost rotation when a pass ran late (notes/30) | FIFO rate (`imu fifo`) differs from 480 × (1 + 0.0013 × FREQ_FINE) by > 1 %, `other`/`ovr` counts grow, or stalls > 50 ms become common |
| IMU I²C clock nominal 1 MHz (BAUD 11 at lsb 24 MHz), EEPROM stays at 480 kHz nominal | `G7_I2C_IMU_HZ` (`g7_board.h`), `g7_iic_imu_clock` (`g7_eeprom.c`), CDC `iic baud` | 2027-01-01 `imu bench`: a byte takes ~21 nominal periods + 6 µs (real SCL below nominal); 12-byte read 765 → 420 µs, 63-byte 3315 → 1805 µs, 0 errors in 600 reads and the FIFO runs; LSM6DSV16B max 1 MHz | IMU read errors (`imu ?` errs) or NACKs; another IMU part; lsb clock changes from 24 MHz |
| sampled once per app tick (~100 Hz, latest sample, no FIFO) | `g7_imu_tick` | simplest; stock likely reads faster | gyro still feels less smooth than stock → read the FIFO / average |
| factory cal EEPROM 0x1820 (read-only): gyro bias seed + accel offsets; first still window may replace the seed in full | `g7_gyro_seed_factory`, `g7_imu_tick` | stock record (notes/20 §3); this unit 0,0,−2 / 99,34,1013 | aim drifts at startup |
| BT poll request 8 slots (5 ms) via LMP QoS at link setup | `G7_BT_QOS_DEFAULT_SLOTS` (`g7_bt.c`), CDC `btqos` | PacketLogger 2026-12-23: without it the Mac polls ~35 ms → reports in clumps of ~3; with it even 10 ms | battery life worse; report tick goes faster than 10 ms (then request ≤ the tick) |
| init 3 tries, 5 s apart | `g7_imu_tick` | sensor may be slow after power-on | |
| axes: yaw right = −gx, pitch up = +gy, roll right = −gz, up = (ax, ay, −az) | `g7_gyro.c` | measured 2026-12-22 (tilt vs integrated gyro, user sweeps) | other board revision |
| bias: 1 s still window, gyro spread ≤ 28 LSB, accel ≤ 200 LSB, update only within 10 LSB (0.7 °/s), EMA ¼ | `STILL_*` | rest noise ~±3 LSB; a slow steady turn must not be learned | drift visible at rest |
| `imu zero`: 3 s, spread ≤ 60 LSB | `ZERO_SPREAD` | hand-held still is noisier | zero refuses too often |
| gravity low-pass ⅛ per tick | `g7_gyro_tick` | ~80 ms; tilt reference for player space / D-pad | D-pad lag or player-space errors in fast motion |
| default horizontal = yaw+roll (space 0): |(yaw, roll)| signed by yaw+roll, fading to 0 as they oppose | `turn_r` in `g7_gyro_tick` | 2026-12-23 recording: this user holds the pad nearly face-up and sweeps by rolling; player space gave X gain 0.41 ± 0.37, yaw+roll 0.94 ± 0.18 (`probes/gyro_replay.c`) | another grip, or diagonal twists feel wrong |
| player space (now space 3) relax 1.41, capped at √(yaw² + roll²) | `YAW_RELAX_Q8` | Jibb Smart / GyroWiki; yaw + roll overcounted horizontal up to 1.4× ("horizontal more pronounced", 2026-12-23) | horizontal vs vertical still unequal |
| MOUSE defaults: sens 2.5 (10 counts/°), boost +20 % reached linearly at 80 °/s, tightening 0.6 °/s, Y ratio 75 %, smoothing below 1.5 °/s (40 ms window, full raw above) | `g7_remap.c` identity, workbench `createDefaultProfile` | 2026-12-23 user: old curve (subtractive 1.2 °/s gate, up to 4.5× at 200 °/s) "starts too slow, ramps up too much" | user retune results |
| smoothing window 4 ticks (40 ms) | `G7_GYRO_SMOOTH_N` | soft tiered: lag only below the threshold | slow aim feels laggy |
| ADS activation LT > 76 (30 %) | `ADS_LT_THRESH` | half-pull is clearly intentional | |
| sniper 0.4× (102/256) | `g7_gyro.c` | common sniper ratio | |
| stick modes: 1 °/s gate, full deflection 50 + 3·p3 °/s | `STICK_GATE_D10` | rest noise well below 1 °/s | |
| D-pad: engage p1·0.6° / p2·0.4°, hysteresis p3/5°, Bhaskara sin approx (<0.2 % error) | `g7_gyro.c` | integer-only target | |

## 5. Electrical / timing

| value | where | why / basis |
|---|---|---|
| UART2 source clock 48 MHz (`clk_get("uart")`) | `g7_stick_target.c` | baud div and OTCNT depend on it; re-checked every 100 ms |
| CPU (sys/hsb) clock **48 MHz** (was 24), lsb stays 24 MHz | `G7_SYS_HZ` (`g7_board.h`), `clk_early_init` in `g7_setup_arch`, `g7_bt_start` check; CDC `clk` | 2027-01-01: JieLi's BR23 keyboard board runs BT at 48 MHz; SDK lsb limit 32 MHz → hsb/2 = 24 MHz (live `clk`: sys 48000 hsb 48000 lsb 24000 adc 24000 uart 48000 timer 24000 kHz). Set once at boot, never at runtime (FreeRTOS tick). Key-scan `delay()` counts scaled (`G7_DELAY_24M`) to keep the 24 MHz settle times; poll-count timeouts (I²C 20000, LED 20000, ADC 8000) keep ≥10× margin. Power `delay_us` 96 ≥ 48. Classic bench 113 → 197 reports/s (notes/30). Revisit if: USB/BT trouble after boot, key-scan misses, a part wanting a slower CPU, battery life while connected |
| PLED clock source BTOSC 24 MHz | `board.c` | crystal | |
| watchdog 4 s, fed only from app_core | frozen | a hung main loop must reset |
| EEPROM 24C64 on I²C PB4 SCL / PB6 SDA at 480 kHz (stock 0x1e07ffa); writes only 0x0C00–0x15FF, 0x1C00–0x1FFF (`g7_eemap.h`) | `g7_eeprom.c` | stock data protected |

### Power and battery (`src/core/g7_power.c`, `src/target/g7_power_target.c`, notes/22)

| value | where | why / basis | revisit if… |
|---|---|---|---|
| idle off 10 min while connected (`pwr idle`, 0 = never, RAM only) | `G7_PWR_IDLE_OFF_MIN_DEFAULT` | stock uses a profile byte × 60 s (0x1e12c8e); 10 min chosen | pad turns off during cutscenes / long menus |
| no host: off after 5 min | `G7_PWR_NOHOST_OFF_MS` | chosen; stock "connect enter sleep" exists but its timeout is not decoded | turns off while the user is still pairing |
| switch move into/out of the middle acted on after **500 ms** settled (`G7_SW_SETTLE_MS`); restarts only after guard-stable | `app_main.c` g7_mode_tick, notes/24 | dongle <-> BT slides through the middle; 4 x 50 ms switch samples already accept the middle after 200 ms, so a slow slide would restart; stock debounces its own way (counter to 100) | restarts when sliding side to side, or the middle feels slow to take effect |
| pages to the receiver with the local LMP "role switch" feature **off** (the controller stays master; pages to a computer keep it on) | `g7_rs_dongle` / `__wrap_lmp_hci_create_connection`, g7_bt.c; CDC `btrs` | measured 2026-12-26: with it on, the controller asks to become slave on every receiver link and ~1 in 20 switches fail (Role Change 0x35, supervision timeout, re-page +2.7 s); off: 43/43 connects, no drops, ~0.3 s faster | receiver links drop or behave oddly in sniff / at range with the controller as master |
| WIRED (middle): ring blinks while waiting for a USB host to open the gamepad, **dark after 15 s** without one; the pad stays on while 5 V is present | `G7_WIRED_HOST_WAIT_MS`, app_main.c (notes/24) | stock "wire pc wait usb connect over time sleep" (its time not looked up); stock sleeps there, we stay on because a 5 V wake might be level-triggered (power-off with 5 V present not tested) | a slow host opens the gamepad after the ring went dark (harmless: solid again), or the stock time is found |
| WIRED re-enumeration: D+/D- released 150 ms (SDK) + **300 ms** SIE off before HID + CDC comes up | `g7_usb_service`, g7_usb.c | chosen: the host must see a detach to drop the CDC-only device; not measured | macOS/Windows keep the old device or miss the new one |
| WIRED gamepad: 100 ms quiet after the report descriptor, 50 ms stale-report flush | `G7_UH_READY_MS`, `G7_UH_STALE_MS`, g7_usb_hid.c | copied from the receiver (`DG_READY_US`, `DG_IN_STALE_US`, C2 port) | reports missing after plug-in |
| middle switch position, unplugged: off after 1 s (Home up); the radio never runs in the middle; a move into the middle with BT up disconnects (wait up to 1.5 s, re-send every 200 ms), settles 200 ms, then restarts | `G7_PWR_WIRED_GRACE_MS` (g7_power.h), `G7_WIRED_DISC_MS` / `G7_WIRED_RESEND_MS` / `G7_WIRED_SETTLE_MS` (app_main.c) | user decisions 2026-12-25/26: middle = stock "wired" = USB only, off unless on USB; 1 s rides out a cable wiggle; Home up because going off with Home down wakes straight back; disconnect timings copied from the power-off path (`OFF_*`) | the pad goes off while a cable is in (5 V detect PC3 glitches) or stays on unplugged; the host still sees a timeout (reason 0x08) instead of a disconnect |
| Home alone held 5 s arms off; off 300 ms after release; "alone" ignores the back buttons (IDs 17/18/31/32); counts only after Home was up once since boot (the wake press held on is not an off request: 2026-12-29 a held wake press switched the pad straight off again, HYPOTHESES #39) | `G7_PWR_HOME_OFF_MS`, `G7_PWR_RELEASE_MS`; grip mask in `g7_power_target.c` | human factor: long enough not to trigger by a Home tap; off on release so the release press is not sent to a woken host; live 2026-12-25 the grip held ID31 through every Home hold of a test (never armed), and one hold alone was let go at 4.6 s | accidental power-offs, or users let go too early |
| Home wake: on only after Home held 2 s from boot (ring amber meanwhile); let go earlier, or not seen down by 500 ms, and it goes back off | `G7_PWR_ON_HOLD_MS`, `G7_PWR_ON_SEEN_MS` (g7_power.h) | user rule 2026-12-29: a tap must not turn the pad on; counted from boot because the loop starts ~0.2 s after the press (log `power: boot` at 0.18 s); 500 ms covers boot (~0.2 s) plus the key debounce | taps in a bag turn the pad on, or people let go before the ring turns white (then lower it), or boot gets slower than ~0.4 s (raise SEEN) |
| activity: stick \|out\| > 8000 (~25 % deflection), trigger > 25/255, any key, any mouse output | `STICK_ACTIVE`, `TRIG_ACTIVE` | chosen well above rest noise and trigger hysteresis | drifting stick keeps the pad awake |
| keep on while 5 V (PC3) / USB port open / trigger calibration | `g7_power_tick` | charging pad never turns itself off | — |
| battery sample every 2 s (VBG, VBAT, LDO5V in turn), history every 10 s × 32 | `BAT_PERIOD_MS`, `HIST_*` | cheap; ADC shared with triggers | trigger jitter every 2 s |
| VBAT scale: VBG 1168 mV ± trim × 3.2, VBAT channel = ¼ VBAT | `g7_vbat_from_raw` (SDK adc_get_voltage) | same as SDK/stock; on USB reads 4.8–5.6 V (fed from the USB rail via the power path), battery reading not yet measured | unplugged reading is not 3.3–4.25 V |
| EMA shift 3; sane 2500–4600 mV on battery, up to 6500 with 5 V; reseed on 5 V change | `G7_BAT_EMA_SHIFT`, `G7_BAT_*_SANE_MV` | first live USB sample was 5566 mV | — |
| low 3680 mV (clear 3750), critical 3400 mV for 30 s → off | `G7_BAT_LOW_MV`, `G7_BAT_CRIT_*` | typical 1-cell Li-ion knee (~10 %) and cut-off; 30 s ignores rumble sag | low warning comes too late/early once measured |
| percent: OCV table 3400:0 … 3790:40 … 4180:100 | `g7_bat_percent` | generic Li-ion resting curve, not measured | percent jumps under load |
| off sequence: BT disconnect re-sent every 200 ms up to 1500 ms, then 1000 ms settle | `OFF_*` in g7_power_target.c | lets the host see a clean disconnect | host reports "connection lost" instead of a disconnect |

### Rumble motors (`src/sdk_bt/g7_motor.c`, `src/core/g7_rumble.c`, notes/23)

| value | where | why / basis | revisit if… |
|---|---|---|---|
| ch0 PA0 100 Hz, ch1 PB0 18 kHz, ch2 PB7 140 Hz (output channel 2), ch4 PA9 18 kHz | `k_mot` in g7_motor.c | stock init 0x1e07f16; live pr = 59999/1332/42856/1332 at 24 MHz | motor whine (18 kHz) or weak trigger motors |
| duty map: amp 1..255 → 3500..8000 /10000, 0 → off | `G7_RUM_DUTY_LO/HI` | stock table at 0x1e16ee2 (3500 start, 8000 cap) | weak start at low amplitude, or too strong |
| off = pin detached as GPIO low (never a stopped timer) | g7_motor.c | the SDK's duty-0 path stops the timer with cnt = cmp; the C2 firmware saw a pin left high | a motor runs at 0 |
| 5-byte (SDL) rumble without a duration stops after 10 s | `G7_RUM_RAW_TIMEOUT_MS` | a host that dies mid-rumble must not leave motors on; long steady rumble gets cut | games with long constant rumble stop early |
| logical → slot map L→0 R→2 LT→3 RT→1 (100/140 Hz = grips, 18 kHz = triggers) | `g_map` in g7_rumble_target.c | live `rumble id` 2026-12-25: slot 0 bottom left, 1 top right, 2 bottom right, 3 top left | a different G7 board revision, or a host test shows sides swapped |
| CDC test cap 3 s; `rumble id` 400 ms on / 400 ms off, 2 s between slots, 70 % | g7_rumble_target.c | human factor: countable buzzes | buzz counts are hard to tell apart |

### Dongle firmware (`impl/g7pro-dongle/board`, notes/25-custom-dongle.md)

| value | where | why / basis | revisit if… |
|---|---|---|---|
| 30 s without a USB host → restart | `DG_NO_HOST_S`, dg_main.c | no button; the Pico reliably catches a restarting chip but not a cold plug-in. Margin chosen, a host normally needs seconds at most | a slow-booting PC or hub sees the receiver restart |
| 10 s up clears the crash count; 3 bad boots → bootloader | `DG_STABLE_MS`, `DG_GUARD_LIMIT` | chosen, not measured; guard not tested live | firmware can crash later than 10 s |
| 3 s between searches, 15 s pairing limit, inquiry 8 × 1.28 s | `DG_SEARCH_GAP_MS`, `DG_PAIR_TIMEOUT_MS`, `DG_INQUIRY_LEN` | chosen, not measured with our controller | pairing is slow or missed |
| 15 s stuck page | `DG_PAGE_STUCK_MS` | page timeout is 5 s; carried from the C2 port | reconnects hang |
| link supervision timeout 1000 ms (was 8000) | `dg_edr_config.super_timeout` (ms), dg_bt.c | measured 2026-12-23: each side times out on its own value; with 8 s the receiver kept a dead link (and ignored the controller's pages) 7 s longer than the controller | spurious drops in RF noise / at range |
| no page of our own on a Connection Timeout (role switch stays allowed) | 0x6D event not passed to the SDK, dg_bt.c | the SDK's page on 0x08 collided with the controller's. Role switch off was tried 2026-12-23: the controller asks to become slave on every link and, refused, never finished authentication (link stalled 10 s) | the controller stops asking for the switch |
| 100 ms quiet after descriptors, 50 ms stale report flush | `DG_READY_US`, `DG_IN_STALE_US` | C2 port: early writes stuck the endpoint; not measured here | reports missing after plug-in |
| 4 s + 6 s wait for the bootloader after the request | Pico `pio_host.c` | seen back in about 8-15 s in total | the Pico rekeys too early |

## Our EEPROM area map

All three areas were 0xFF in the stock backup; the user approved A and B on 2026-12-22.

| range | content |
|---|---|
| 0x0C00–0x15FF (A, 2560 B) | config blob offsets 0..2559 (notes/18) |
| 0x1C00–0x1EFF (B, 768 B) | config blob offsets 2560..3327 |
| 0x1F00–0x1F7F | BT pairing records (`g7_lkrec.h`) |
| 0x1F80–0x1F9F | trigger record 'GT' (cal + hair flags) |
| 0x1FA0–0x1FBF | stick record 'GS' (centres + spans) |
| 0x1FC0–0x1FFF | free (0x1FF0 used by the `eewguard` refusal test, never actually written) |

## Notes on calibration quality

- The saved spans are only as wide as the sweep. A quick or shallow sweep gives a smaller span, so
  full output comes a little early (harmless, clamped). RT full 148 vs 100 and the stick spans of
  run #2 being up to ~5 % smaller than run #1 are this effect. If full output arrives clearly before
  the mechanical edge, recalibrate with slower, wider circles and full presses.
