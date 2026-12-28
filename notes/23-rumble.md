# 23 — Rumble motors (2026-12-25)

**Status: built and flashed. The motors run from CDC `rumble id` (four slots buzz 1/2/3/4 times),
and each slot's location is identified (below). The host path (BT output report 3) is written but
not yet exercised: the controller is linked through our dongle, which does not forward output
reports yet.**

Code: `include/g7_rumble.h` + `src/core/g7_rumble.c` (report parsing, timing, duty map;
host-tested `tests/test_rumble.c`), `src/target/g7_rumble_target.c` (mailbox, tick, CDC `rumble`),
`src/sdk_bt/g7_motor.c` (MCPWM through the SDK; SDK `cpu/br23/mcpwm.c` built as an SDK unit).
Values: notes/16 "Rumble motors".

## Stock v2.55 (notes/07 §4.6)

- Init 0x1e07f16 ("motro init"): GPIO prep (PU/PD off, output, DIE on, OUT 0) for PA0, PA9, PB0,
  PB7, then the modified `mcpwm_init` 0x1e07b88 four times, duty 1:
  - ch0/timer0 PA0 100 Hz; ch1/timer1 PB0 18 kHz; ch2/timer2 PB7 140 Hz; ch4/timer4 PA9 18 kHz.
  - PB7 is not ch2's hardware pin (that is PB4 = I²C SCL). Stock routes it through output
    channel 2 (`CH2_CH2_PWM_H`) and leaves H_EN clear.
- Duty 0x1e07ad2: `cmpl = cmph = tmr_pr × duty / 10000`, timer kept running (no stop at 0).
- Close 0x1e0ad08: timer and channel disable for all four ("close motor pwm").
- State machine 0x1e16ebc: amp 1..255 → `lo + (hi − lo) × amp / 255`, 0 → off. Table at
  0x1e16ee2 gives 3500..8000 for at least ch2. It reads ch0/ch2 from adjacent bytes
  (+0xca0/+0xca1) and ch4/ch1 from +0xca6/+0xca7: the 100/140 Hz pair and the 18 kHz pair belong
  together: the 100/140 Hz pair are the grip motors, the 18 kHz pair the trigger motors (live
  test below).
- BR23 output crossbar (cpu.a `gpio_output_channle`, same in stock 0x1e07436): IOMAP CON1 bits
  8–11 select channel 0's source, CON3 bits 20–23/24–27 channels 1/2; the pin takes the channel
  when PU = PD = 1, with OUT and DIE picking which channel.

## Our implementation

- Pins and frequencies as stock. Live: `rumble: motors ready clk=24000000 pr=59999/1332/42856/1332`.
- Off is always a detached pin driven low: H_EN cleared for the hardware pins, PB7 taken off the
  crossbar (PU = PD = 0, plain output low). The SDK's `mcpwm_set_duty(0)` stops the timer with
  cnt = cmp; the C2 firmware found that can leave a pin high, so it is never used at 0.
- ch2's H_EN is never set (it would drive PB4 = SCL and break the EEPROM/IMU bus).
- Host requests: BT output report 3. Payload length picks the format:
  - 5–7 B: SDL GameSir (3537:1022) `[en][LT][RT][left][right]`, 0..255, no duration
    (stops after 10 s unless refreshed);
  - ≥ 8 B: Xbox One S BT `[en][LT][RT][left][right][on×10ms][off×10ms][repeat]`, 0..100;
  - 1 B: the keyboard LED report (same ID 3), ignored.
- Stops on link loss (transition), on the power-off sequence, and at the end of its timing.
- Motor locations (live `rumble id`, 2026-12-25, user report "1 bottom left, 2 top right,
  3 bottom right, 4 top left"; the user typed "2" for the third group, read as 3):
  - slot 0, ch0 PA0 100 Hz: left grip;
  - slot 1, ch1 PB0 18 kHz: right trigger;
  - slot 2, ch2 PB7 140 Hz: right grip;
  - slot 3, ch4 PA9 18 kHz: left trigger.
- Logical → slot (`g_map`): left → 0, right → 2, LT → 3, RT → 1.
- CDC: `rumble` (status), `rumble off`, `rumble id`, `rumble <slot> <pct> [ms ≤ 3000]`,
  `rumble host L R LT RT` (posts a 5-byte report, as from the host), `rumble map L R LT RT`.

## Hosts

- SDL (macOS/Linux) drives 3537:1022 with the 5-byte report (`SDL_hidapi_gamesir.c`). It skips
  Windows because stock declares no such output report. Our descriptor declares output ID 3 only
  as the 1-byte keyboard LEDs, so Windows would reject the 6-byte write too.
- Through the dongle (3537:01AC on the Mac): the dongle passes a USB SET_REPORT with report 3 and
  ≥ 5 payload bytes to the controller as a BT HID output (`dg_bt_output`, sent from a 2 ms timer as
  HIDP 0xA2; newest wins; dropped when not connected; the 1-byte keyboard LED report is not
  passed). Flashed 2026-12-25 21:5x. macOS hidapi accepts the 6-byte write on the keyboard
  collection although the descriptor declares report 3 as 1 byte; the dongle logged 4 of 4 sent,
  0 failed. Dongle CDC `stats` prints the counts.
- Windows XInput / macOS GameController rumble need a recognised identity (e.g. Xbox One S BT
  045E:02FD): a product choice for the user, not done.
