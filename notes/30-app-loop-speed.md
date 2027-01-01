# 30 — App loop speed, trigger ADC, IMU FIFO (2027-01-01)

The app loop (`g7_app_core_task`, prio 1) samples keys, triggers, sticks, IMU, runs the engine and
sends reports. CDC `loop [0|2|4|6|8|reset|bench 0|1]` sets its period and prints per-pass work
and section times; `trig div`, `trig bench div`, `imu fifo`, `imu bench`, `iic baud` control and
measure the parts below. Bench probe: `probes/hid_rate.m` (Mac side, sequence byte in the report).

## Why "5 ms"

- **Mac Classic poll:** the controller asks for a poll interval in Bluetooth slots (625 µs), even
  counts only → 3.75 / 5 / 6.25 ms…; 4 or 6 ms cannot be requested. 8 slots (5 ms) was chosen on
  2026-12-23 as half the 10 ms report tick (notes/19); 6 slots (3.75 ms) measured no faster at 48 MHz
  (2027-01-01, HYPOTHESES #50), so it stays 8.
- **Loop period:** the SDK 2 ms `usr_timer` (`timer1_isr`, ISR context) gives 2/4/6/8 ms; 5 ms would
  need a free hardware timer (TIMER0/2/3, IRQ 4/6/7). Default is still 0 = wait for the 10 ms OS
  tick (`os_time_dly(1)`).

## Measurements

Classic bench (one report every pass, Mac `hid_rate`, 12 s), trigger divider 6:

| period | reports/s | gap p50 / p90 / p99 |
|---|---|---|
| 0 (OS tick) | 90.8 | 10.0 / 16.3 / 45 ms |
| 8 ms | 108.7 | 10.0 / 12.2 / 39 ms |
| 6 ms | 110.1 | 10.0 / 12.5 / 43 ms |
| 4 ms | 109.9 | 10.0 / 12.5 / 46 ms |
| 2 ms | 110.3 | 10.0 / 12.6 / 43 ms |

- Every timer period gives the same rate: the loop is **CPU bound** at 24 MHz. HYPOTHESES #47
  (disproved): the link acknowledges at once (send→done < 3 ms for 97 %), the controller itself
  only sends every 6–12 ms. When a report goes out every pass the BT stack tasks preempt the loop
  and stretch every section by ~40 %.
- Idle pass, divider 6, before today's changes: triggers 1.84, IMU 0.81–0.93, engine 0.66–0.84,
  send 0.4–0.5, keys 0.13, sticks 0.12, LEDs 0.06 ms ≈ 4.1–4.7 ms.
- At period 0 a pass that overruns the tick waits for the next one (20 ms gaps, p90 16 ms).

## Trigger ADC divider 6 → 3 (default)

- `trig bench div` (1000 conversions per trigger per divider): 75 / 42 / 26 / 19 µs per
  conversion for dividers 6 / 4 / 3 / 2.
- At rest, means identical (LT 523, RT 520) with identical spread for every divider.
- Both triggers held fully (`probes/trig_div_fullpress.py`, two runs): div 3 within 0…+6 counts of
  div 6 at ~900–940. Run 1 rises steadily across the four dividers (measured one after another),
  which looks like grip pressure, not a divider offset.
- Note: full press read 915–942, below the register's "full ~988–1006" (revisit if a full press
  reads under ~950). Check whether both triggers still reach 255 at full press.
- Effect: trigger scan 1.84 → ~0.95 ms per pass; bench at period 4 109.9 → 125.2 reports/s, at
  period 0 90.8 → 95.7/s (p90 16.3 → 13.7 ms).

## IMU: real rate, I²C cost, FIFO drain (default)

- **The gyro and accel run at 480 Hz, not 960** (HYPOTHESES #48): stock `CTRL2/CTRL1 = 0x08` is
  `*_ODR_AT_480Hz` in ST `lsm6dsv16b_reg.h` (960 Hz = 0x9). The FIFO fills at 476/s = 480 ×
  (1 + 0.0013 × FREQ_FINE −4). The accel output registers at 0x28 are Z, Y, X on this chip (the
  12-byte read always used that order; the engine's signs were fitted to it).
- **I²C cost** (`imu bench`, 200 reads each): a byte takes ~21 nominal clock periods + 6 µs, so the
  real SCL is well below the nominal rate:

  | nominal clock | 1 B | 12 B | 63 B |
  |---|---|---|---|
  | 480 kHz (BAUD 24, stock) | 215 µs | 765 µs | 3315 µs |
  | 706 kHz (BAUD 16) | 160 | 540 | 2300 |
  | 1 MHz (BAUD 11) | 125 | 420 | 1805 |

  The IMU now uses nominal 1 MHz (the LSM6DSV16B maximum; real is lower), 0 errors; the EEPROM keeps
  the stock clock (`g7_iic_imu_clock` switches inside the bus lock; only the IMU clock can change).
- **FIFO drain:** one instantaneous sample × pass time aliased and lost rotation whenever a pass ran
  late. Now the gyro is batched at 480 Hz (BDR = ODR; a higher BDR adds no samples, and the span math
  would then halve the mouse speed), continuous mode, and every pass reads FIFO status, all queued
  words (burst reads roll over 0x7E → 0x78: 9 words per transfer), and the accel. The mean rate over
  count × trimmed sample period goes to `g7_gyro_tick_us` (microsecond variant; the ms entry point
  gives bit-identical results, host-tested). More than 50 ms queued = stalled pass: flushed, as the
  old 50 ms dt clamp did. 33 s live: 476.2 words/s, 0 empty, 0 flushed, 0 foreign tags, 0 overruns,
  max 10 per pass.
- **Cost:** IMU section 0.48 ms (single 12-byte read at 1 MHz) → 1.5 ms per pass (status 0.15 +
  ~5 words 1.0 + accel 0.3). Idle pass with all of today's defaults ≈ 4.0 ms (was ~4.1–4.7).
  Classic bench at period 0: FIFO on 90.6/s p90 18.8 ms, FIFO off 95.4/s p90 13.8 ms; at period 4
  115.6/s (125.2 before the FIFO). The bus wait is the whole cost: an interrupt-driven I²C transfer
  started at the top of the pass would hide it.

## Loop rate independence and the 4 ms default (2027-01-01, later)

Everything that counted passes as 10 ms now uses milliseconds; at a 10 ms tick the results are
identical (the 19 host suites pass unchanged, new tests run the same scenarios at 4 ms):

| was | now |
|---|---|
| gyro still-bias window 100 ticks | 1 s of accumulated dt (`STILL_US`) |
| `imu zero` 300 ticks | 300 × 10 ms whatever the tick (`zero_left_us`) |
| gravity low-pass ÷8 / ÷64 per tick | same time constants (80 / 640 ms), step scaled by dt |
| mouse smoothing mean of the last 4 ticks | time-weighted mean of the newest 40 ms (ring of 20) |
| cursor keys 8 counts per tick | 8 counts per 10 ms with a carry (`cur_step`) |
| trigger rest follows after 10 higher samples | after 100 ms above rest (`G7_TRIG_UP_MS`, `g7_trigger_feed_ms`) |
| mode switch sampled every 5th scan | every 50 ms (`g7_sw_due`) |
| PLED heartbeat every 100/10/20 scans | every 1000/100/200 ms (`g7_pled_tick`; emu check uses `g7_pled_toggles`) |
| runtime Home+Options 30 scans in a row | held 300 ms and ≥ 10 scans (`g7_combo_held`; recovery path) |

Left on purpose: the boot guard's 300 scans (the loop stays on the 10 ms tick until it clears),
the key debounce settle window (its `changed` word is only logged), `g7_log_watch` every 16 passes
(it only reads RAM; jam detection is 1.5 s), the trigger 8-sample warm-up (boot only).

**Default loop (`G7_LOOP_DEFAULT_MS` 4):** on the 2 ms usr_timer only while a host takes reports
(guard cleared, and BT connected or the wired gamepad opened); boot, pairing, charging and idle stay
on the 10 ms OS tick. CDC `loop 0` = always the tick. While connected the loop runs back-to-back at
24 MHz (passes take 4–8 ms): the CPU no longer idles then.

Flashed in three steps (recovery-path rule): timings; then the Home+Options hold, after the ROM
power-on combo (Home+Menu from off) was confirmed live; then the default loop, written from UBOOT
entered with the new runtime Home+Menu hold (its first live test: works). CDC `boot` verified live
afterwards. Live with the Mac: the loop switches to the timer by itself once connected; bench (a
report every pass) **113.4 reports/s, p50 10.0, p90 11.7 ms** (old default with the FIFO 90.6/s,
p90 18.8 ms); idle ~190 passes/s; FIFO 474 samples/s, nothing lost.

## CPU 24 → 48 MHz (default, 2027-01-01)

**How the SDK sets the clocks** (`cpu.a(clock.c.o)` is LLVM bitcode; Homebrew `llvm-dis` rejects its
debug info, but the JL clang compiles it: `clang -target pi32v2 -S -x ir clock.c.o`):

- `clk_get()` names: `"sys"` → sys, `"lsb"`, `"sd"`, `"spi"`, `"adc"`, `"mcpwm"`, `"plnk"` → **all the
  lsb clock**; `"uart"` → `clock_get_uart_freq()`; `"timer"` → its own (24 MHz). hsb via the exported
  `clock_get_hsb_freq()`.
- `sys_clock_limit` (per voltage level, 20 B rows): level 0 = hsb 96, **lsb 32**, SFC 64, P33 32 MHz.
  `__hw_clk_limit` picks the smallest divider that brings a clock under its limit, so lsb = hsb/2 =
  **24 MHz at 48 MHz** (at the old 96 MHz boot it was 96/3 = 32, as logged then).

So the change is CPU-only: I²C, LED SPI, ADC, MCPWM keep their clocks and dividers; the stick UART
was already 48 MHz.

**Change:** `G7_SYS_HZ` 48 MHz (`g7_board.h`) → `clk_early_init(PLL_BT_OSC, 24 MHz, G7_SYS_HZ)`; set
once at boot before the tick timer starts, never switched at runtime. `g7_bt_start()` compares against
`G7_SYS_HZ` instead of the SDK demo board's `BT_NORMAL_HZ` (24 MHz), so BT does no `clk_set`. The two
key-scan `delay()` calls (CPU-cycle loops, phase settle) scale with `G7_DELAY_24M()` to keep their
24 MHz duration. Poll-count timeouts keep ≥10× margin (I²C 20000 spins ≈ 2 ms vs ~21 µs per byte;
LED SPI 20000 ≈ 2 ms vs 0.3 ms per frame; ADC 8000 vs 26–75 µs). The power-on UBOOT combo check runs
before `clk_early_init`: unaffected. Power `delay_us` was already 96. ADC dividers now follow
`clk_get("adc")` (`g7_adc_clock_init`, same 6/3 at 24 MHz). CDC `clk` and a boot line print the tree.

**Live (Mac, Classic):**

- `clk` kHz: sys 48000, hsb 48000, lsb 24000, adc 24000, uart 48000, timer 24000.
- preflight + emu PASS (emulated ticks per instruction halve; guard still clears, 686 scans), read-back
  verify OK, guard stable after 300 scans, CDC `boot` → UBOOT in 2 s → `flash.sh reset` → firmware.
- `eewguard` PASS, `imu ?` errs 0, FIFO 476.5 words/s (0 empty/flush/ovr), triggers 0 ADC errors with
  unchanged rest (523/520), sticks 0 bad frames. A/B presses seen; both triggers fully held read raw
  1015, HID 255 (`probes/press_watch.py`).
- Idle with the Mac connected: ~2.6 ms of work per 4 ms pass (was 4–8 ms, back-to-back), so the CPU
  idles again between passes.
- Bench (a report every pass, 12 s): **196.6 reports/s**, gap p50 4.1, p90 10.3, p99 42 ms, 2359 sent
  / 2359 received (was 113.4/s, p50 10.0, p90 11.7 ms at 24 MHz). p10 0.03 ms: reports often arrive
  two at a time.
- **What limits ~196/s now** (A/B, reconnecting the Mac link for each poll setting, 12 s each): poll
  8 slots 195.4 / 195.3/s, 6 slots (3.75 ms) 196.9 / 195.4/s, loop 2 ms 197.6/s vs 4 ms 195.8/s, 0 lost
  everywhere (HYPOTHESES #50, #51). Neither the poll nor the loop timer: with a report every pass a
  pass takes 4–8 ms (2.6 ms idle), so each report costs ~2.4 ms of CPU in the BT stack (its tasks
  preempt app_core; app_core's own `send` is ~0.2 ms). The loop is CPU bound again, at twice the rate.
  One run right after a reconnect read 132/s with 148 gaps of 30–50 ms: let the link settle >5 s.
- The p99 gap stays ~40 ms at every setting and clock (24 MHz too): not the controller's pass time.
- Stick slips (late UART IRQ, handled, no data lost): 324 in 1.14 M frames (notes/14 had 12 in 549 k);
  more frequent IRQ-off trigger ADC reads at the 4 ms loop are the likely cause. Watch, not a fault.

## Next (in order)

1. Poll stays 8 slots (5 ms): 6 slots measured no gain and costs radio time on both sides.
2. Interrupt-driven I²C so the FIFO drain overlaps the rest of the pass (IMU is still the biggest
   section, ~0.8 ms idle).
3. Where the ~2.4 ms per report goes in the BT stack (btstack/btctrler tasks): profile per task.
   **Not pursued** (user decision 2027-01-01: limited returns, see payoff below).
   What is known: the per-report cost halved with the clock (24 MHz: 8.8 ms per pass − ~4.0–4.5 ms
   idle ≈ 4.5 ms; 48 MHz: 5.1 − 2.6 ≈ 2.4 ms), so it is cycles (or flash-cache stalls, whose SFC clock
   also follows hsb), not waiting on the radio: ~110 k cycles per ~12-byte report at either clock,
   far more than a HID send should need. Method if pursued: a timer ISR that records the interrupted
   PC into a histogram, mapped to ELF symbols (blind to time spent with interrupts off). The libraries
   are closed, so the levers are config switches, stack logging, moving hot functions into RAM via our
   linker script, or calling a lower send layer. Payoff even on success is bounded: the 5 ms poll
   already caps the rate at 200/s (196 now); ~1–2 ms less latency per report, more only together
   with a 3.75 ms poll, plus battery.
4. **Next (own thread):** the ~40 ms p99 gaps (all settings): `lq` retransmit counts vs Mac-side
   scheduling (other links). Handoff in notes/TODO.md.
   1 % of gaps at ~196/s is about two 40 ms stalls per second, probably more noticeable (gyro aim)
   than item 3. Candidates: retransmit bursts (Wi-Fi on the same channels), the Mac's other radio
   work (LE scanning for Handoff/AirDrop, other BT links), the controller's own page/inquiry scan.
