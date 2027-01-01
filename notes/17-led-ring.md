# 17 — LED ring (Xbox button)

Status 2026-12-22: working, shows status by default (HYPOTHESES "LED chain" rows).
Code: `src/core/g7_led.c` (SPI encoding + status renderer, 89 host checks in
`tests/test_led.c`), `src/target/g7_led_target.c` (SPI1 driver, console).
Prior art: SDK `cpu/br23/led_spi.c`, GameSir C2 open firmware `ws2812_spi.c` (Apache-2.0).

## Hardware (measured)

| item | value |
|---|---|
| bus | SPI1 DO only, **PC5** (IOMAP CON1 bit4 = port 'B'), `CON = 0x4021`, SPI1 @ `0x1E1D00` (CON, BAUD +4, BUF +8, ADR +0xC, CNT +0x10; 32-bit slots match br23.h here) |
| clock | `clk_get("lsb")` = 24 MHz → BAUD 2 = 8 MHz data, BAUD 23 = 1 MHz reset |
| protocol | WS2812-style, one SPI byte per bit: `0x7C` = 1, `0x60` = 0 (SDK). Stock's `0xFC/0xC0` @ 6.7 MHz looked identical (`led stock`) |
| chain | **4 pixels**: 0 top-left, 1 top-right, 2 bottom-left, 3 bottom-right (reading order, not around the ring). Pixels 4–8 of stock's 27-byte table light nothing visible |
| colours | **not RGB**. Wire byte 1 ("G", `rgb[i][1]`) = **white**, byte 2 ("R", `rgb[i][0]`) = **amber**, byte 3 ("B") looked the same as white (alternating G/B every 2 s: no visible change) |
| power | no enable pin needed (C2 needs PB9; the G7 lights with PC5 alone) |
| brightness | 0x30 clearly visible; default status level 0x40, steady states at 1/2 or 1/8 of it |
| PLED (PA5) | still drives nothing visible |

## Firmware behaviour

- Starts only after the guard-stable mark (~3 s), like BT autostart; early boot unchanged.
  Exception: a wake by Home alone starts it at the first loop tick (~0.2 s) for the amber
  power-on hold (notes/22).
- Frames are sent from the app_core loop when they change, plus a 1 s refresh (~0.3 ms each).
- SPI waits are bounded (20000 polls). After 2 timeouts the output latches off and logs
  `led: SPI1 not completing`; any `led` command re-arms it. pi32emu does not model the SPI
  done flag, so this path runs there.
- **Status patterns** (`g7_led_render`, priority top to bottom):

| state | ring |
|---|---|
| woken by Home, held for power-on (first 2 s) | solid amber, all four, full level |
| event: saved (calibration, both triggers) | 3 white blinks (150 ms) |
| event: aborted / a trigger kept its old cal | 3 amber blinks |
| event: hair trigger ON / OFF (M + LT/RT 2 s) | that side's half (TL+BL or TR+BR) solid white / amber for 600 ms |
| calibration step 1 (hands off, press A) | solid amber |
| calibration step 2 (sweep, then A) | amber spinner, clockwise TL→TR→BR→BL, 200 ms/step |
| connected (BT link up; or in the middle position, where the pad only runs on the cable) | steady white, 1/2 level |
| not connected: reconnecting, or radio not running outside the middle (Home connects) | white blink 0.5 s on / 0.5 s off |
| waiting to be paired (BT up, no saved host for the switch side) | fast white blink, 4 per second |
| low battery | the same pattern in amber |
| off / Home held for off / restarting into the middle | dark |

User rule 2026-12-26: solid = connected, blink = not connected, off = off, amber = something
wrong (low battery, calibration). User rule 2026-12-29: amber while Home is held to turn on. Kept: fast blink for pairing, amber when low, the short
confirmations above. The old 1/8 steady "BT off" state is gone (it read as "nothing changed" in
the middle-switch test). The ring latches its last frame through a reset, so the restart into the
middle blanks it first (`g7_led_off_now`). Middle "connected" is only "on the cable" until the
wired gamepad gives a host-configured state.

- Console: `led` (status), `led auto`, `led bright <1-255>`, and the manual commands
  `off | all rrggbb | set <i> rrggbb | only <i> rrggbb | groups | n <1-9> | stock`
  (rr = amber, gg = white on the ring). A manual command stops the status display until `led auto`.

## Found on the way

- **Combo hold timer bug (fixed):** `hold_t0 = now_ms | 1u` put the start 1 ms in the
  future for even `now_ms`, so the elapsed time wrapped and about half of all M+LT/RT
  and M+View+Menu presses fired instantly. The live log showed hair toggles 0.36 s apart.
  Fixed with an explicit held flag; re-tested live: taps ignored, each 2 s hold toggles once.
  This probably explains some of the earlier "combo didn't/did start" confusion.
- **pi32emu frame limit again:** with LTO, app_core's frame reached 136 B (`[sp+0x80]` store
  traps in pi32emu). Moving the engine step and the per-tick peripherals into noinline
  helpers (`g7_engine_step`, `g7_periph_tick`) brought it to 100 B.

## Open

- Battery/charging states (amber is the natural low-battery colour) once the battery ADC is used.
- Whether byte 3 is a second white die or the same one (cosmetic).
