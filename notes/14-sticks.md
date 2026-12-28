# 14 — Analog sticks (hjc723 stream on UART2)

Status 2026-12-21: working end to end over BT HID on the Mac (custom firmware,
`impl/g7pro-fw`). HYPOTHESES #27 proved, #28 disproved (our scaling bug), #29 untested
(superseded), #30 partly proved, #31 proved (stored calibration).
Every physical constant used here is listed in notes/16-physical-compensation-register.md.

## Hardware (measured)

| item | value |
|---|---|
| chip | hjc723 stick sensor chip, streams by itself (receive-only for the MCU) |
| power | **PA6 output high** = stock "open pedestal power" (`0x1e0827c`, close `0x1e145cc`). With PA6 low, PA3 is idle (0 edges / 200k samples); high: ~19k edges. Board init leaves PA6 output low; `ut2_open()` drives it high. (PA6 has no effect on the hall triggers, notes/13.) |
| line | UART2 RX **PA3** = UT2 channel 0 (`gpio_set_uart2(0)`: IOMAP CON3 (0x1e5124) bit 11, CON1 bits 14-15 = 0; it also makes PA2 an output, which we put back to pull-down input like stock `0x1e0bf7c`) |
| rate | **500000** on the wire: BAUD divisor 23 at clk_get("uart") = 48 MHz (wire = clk/4/(div+1)). Frames lock first try. |
| frames | 4 bytes `[ID, hi, lo, CRC8 poly 0x31 init 0]`, IDs 0xAA LX, 0x55 LY, 0xCC RX, 0x33 RY; ~1250 frames/s per axis (~20 kB/s); 15-bit values |
| rest (this unit) | LX ~15975, LY ~16660, RX ~16860, RY ~15940 (±15 noise) |
| travel (circle sweep) | LX 7255-26834, LY 7357-27383, RX 6184-29010, RY 4856-27267 (half travel 9600-12400) |
| directions | raw **LY falls pushing up**, raw **RX falls pushing right**: exactly the two axes stock inverts (`0x1e08d62` / `0x1e08e52`) |
| snapback | release from full: raw overshoots past centre by 10-48 % of full scale for ~30-80 ms depending on direction (trace: LY 6500 -> 7795 -> 15720 -> 16725 -> 17544 -> centre 16650) |

### UART2 register layout (important)

`br23.h`'s `JL_UART_TypeDef` (packed u16/u8 fields) is **wrong for this part's
UART2 as used by stock**. Every register sits on its own 32-bit slot (stock open
`0x1e07670`, baud `0x1e0727a`, ISR `0x1e1f9ba`):

| reg | offset |
|---|---|
| CON0 | +0x00 (stock writes 0x3400, then \|= 0x68) |
| BAUD | +0x08 |
| OTCNT | +0x10 (stock 6000 = 1 ms at lsb 6 MHz) |
| RXSADR / RXEADR / RXCNT | +0x1C / +0x20 / +0x24 |
| HRXCNT | +0x28 |

Writes at the packed offsets read back 0 and the receiver never raised RX/OT
pending (measured). CON0 bits: 0 EN, 3 RX-threshold IE, 5 timeout IE, 6 RX DMA,
7 flush count (RDC), 10/12/13 clear OT/RX/TX pending, 11 OT pending, 14 RX pending.
Stock's baud formula is `((clk + b/2)/b) >> 2` (no -1); the SDK's has -1. We use the
SDK formula; 500000 then gives divisor 23.

The UART2 IRQ is index 20 (prio 3 like stock). Our handler is
`g7_ut2_isr` (`__attribute__((interrupt("")))`, flash).

## Firmware design (`src/core/g7_stick.c`, `src/target/g7_stick_target.c`)

Adapted from the GameSir C2 open firmware (Apache-2.0: `drivers/hjc_stick.c`,
`drivers/stick_axis.c`, `sdk/patch_sdk.py` UART2 HRXCNT fix).

- **Receiver:** 2 KiB DMA ring, interrupt every 128 B plus 1 ms idle timeout. The read
  index advances by HRXCNT, the hardware count (the SDK's `+= frame_length` loses
  bytes). Frames are parsed in the IRQ (sliding 4-byte window, CRC8,
  jump/agree glitch filter 4096/1024, skip bit-15 values). The app_core tick
  takes the mean of all values since the last tick.
- **Start sequence** `ut2_hw_start()`:
  - Used for open, realign and baud changes; it is the only sequence measured to work.
  - Order: CON0 = clears (all off) → ring addresses/RXCNT → CON0 \|= RXDMA\|OTIE\|RXIE → EN off → BAUD/OTCNT → EN.
  - A partial restart (EN/RXDMA off, RDC, addresses, on) **stopped all reception**, and the stick values froze. Never do that.
- **Robustness:**
  - The baud search (C2 list, 500000 first) checks every 100 ms.
  - The baud is re-set when `clk_get("uart")` changes.
  - **Stall watchdog:** no frame for 200 ms → sticks to 0 and the receiver restarts.
  - **Self-heal:** more than 1 % bad frames in 1 s → the receiver restarts (realign).
- **Axis processing (per axis):**
  - Centre: settle 1 s, then the mean over 1 s with the stick still (3 odd readings in a row restart it); values outside 8000–24000 are skipped.
  - Slow re-centre within ±400 raw (~10 s time constant) to follow drift.
  - Per-direction span starts at 9000 (below every measured half travel, so full output is always reachable). It grows to the furthest travel seen after 200 ms without an L3/R3 click (a click pushes the magnet past the travel). Full output comes 400 raw before the span.
- **Per stick:**
  - The radial dead zone is 1600 of 32767 (~5 %), rescaled to full and clamped to a circle.
  - Anti-snapback: for 100 ms after the stick was more than 50 % out, any vector on the opposite side of the centre (negative dot product) is output as 0. Configurable: `stick snap <ms>`, 0 = off.
- **Output:** `g7_stick_out()` is ±32767 with ly/ry up-positive. `app_main` divides by 16 for the core's **−2048..2047** convention (`g7_hid` `axis_center` /16 → 8-bit HID). Feeding ±32767 unscaled saturated every deflection past ~6 % (#28).

CDC: `stick` (stats + per-axis raw/min/max/phase/centre/spans/out), `stick reset`
(min/max), `relearn`, `diag` (registers, PA3 edge count), `trace` + `dump <axis> [from]`
(10 s raw ring in the `eeprom` dump buffer), `baud <div>`, `reopen`, `snap [ms]`.

## Verification (BT HID on the Mac, 2026-12-21)

- **Ramps:** smooth, with 183–214 distinct HID values per axis; a quarter push gives a proportional ~25–40 %.
- **Directions:** all four correct.
- **Circles:** clamped round; diagonal (98, 75) gives r ≈ 123.
- **Snap test:** 8 push-and-release snaps, 4 per stick, gave **0 opposite-side reports**. Before the filter they reached up to 61/127.
- **Stream:**
  - 549k frames, 0 bad, 12 late IRQs handled (slips), 0 stalls.
  - In one boot, a run of misaligned parsing (~3 % bad, 4.12 B/frame) started right after a late IRQ. The self-heal realigned it within 1 s.

## Stored calibration (done 2026-12-22, HYPOTHESES #31)

- **Record:** EEPROM 0x1FA0, 32 bytes. 'G','S', version 1, flags (bit0 valid), then per axis LE u16
  centre / span_neg / span_pos at bytes 4..27, CRC16 (`g7_lkrec_crc16`) at byte 30.
  Code: `g7_stkrec_encode/decode` (`src/core/g7_stick.c`), loaded by `g7_stick_init()`.
  Valid spans are 6000–16000; anything else is rejected and boot learning is used.
- **With a record:** no boot centre learning, fixed spans (`g7_stick_axis_set_cal`); only the slow
  ±400 re-centre still runs.
- **Re-centre pause:** while the *partner* axis is more than 400 raw off centre, the slow re-centre
  is paused (`hold_centre`). Without it, a stick held up at boot dragged LX's centre 15930 → 15736.
- **Calibration** is part of the M+View+Menu procedure (hold all three 2 s, notes/13). Rest is
  averaged in stage 1; min/max over the sweep in stage 2. Each stick saves on its own; a missed
  stick keeps its old record. New extremes (≥256) restart the 120 s stage timeout.
- `stick cal` shows the record and stage; `stick cal clear` erases it (boot learning comes back).
- Values on this unit and every other physical constant: **notes/16-physical-compensation-register.md**.

## Open items

- **Root cause of the misalignment** (#30): HRXCNT seems wrong now and then on a late IRQ. The self-heal covers it.
- **Stock factory stick calibration** EEPROM 0x1700 / 0x1720 (30 B each, sentinel a6 6a at bytes 28/29):
  - Values: 0x1700 `3df4 3e30 1a77 6841 10b9 6470 4007 3d2e 4006 3a3c 4013 3b82 4015 3dd1`; 0x1720 `3ecb 3ea9 0e63 6844 12a2 6c31 400c 3b05 4006 3c7f 4005 3e3b 4005 395f`.
  - Words 2–5 look like X min/max and Y min/max in stock's (LY/RX-inverted) frame. E.g. 0x1720 X 3683/26692 vs RX inverted 3757/26583, and Y 4770/27697 vs RY 4856/27267.
  - Words 0/1 (centres?) and 6–13 are not decoded. These records are not used (read-only anyway).
- 8-bit HID stick axes (descriptor). Consider 16-bit.
- PA6 off in sleep/power-off paths, when those exist.
- Response curves and per-profile dead zones (Nexus-style).
- Once, `stick` status printed nothing while the receiver was dead after a bad restart (other subcommands still worked). Not seen since.
