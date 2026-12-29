# 28 — Link quality of the controller-receiver Bluetooth link

Question (2026-12-29): inputs seem to go missing when something blocks the line of sight
between controller and receiver. Could part of the latency budget buy reliability (FEC,
redundancy)?

## What the link already does

- Bluetooth Classic ACL, receiver = master. Every baseband packet is acknowledged and resent
  in the next slot pair (1.25 ms) until it gets through, so a short hit makes a report late,
  not lost. A broadband fade (body, desk) lasting tens of ms is longer than any FEC interleave
  worth its latency; only link margin helps there (TX power, robust packet type, placement).
- Controller send path (`app_main.c` loop, `g7_bt_send`): the input scan runs every 10 ms
  (~100 reports/s at most); one report in flight; a refused send keeps the report dirty and
  the newest state goes out when the link is free (no stale backlog). What a stall can lose:
  a press + release made while one report waits (state-only reports carry no history).
- The SDK raises TX power (`bredr_pwr_set(lc,0,9)`) only after ~625 ms of silence
  (notes/21): it normally runs below that level (default not yet read).
- `bredr_get_rssi_for_address(addr)` (btctrler.a) returns the link's RSSI in dBm
  (live: −41 dBm at ~1 m, −63 dBm worst body-blocked).

## Monitor (`lq`, firmware)

`src/core/g7_lq.c` (host tests `tests/test_lq.c`), fed from the app loop (scan), `g7_bt_send`
(sent, inside the scheduler-suspended send), the send-done callback, the disconnect event and
RSSI sampling (10/s) in `g7_bt_poll`.

- `lq` — totals since reset: reports, delay histogram (change seen by the scan → radio done:
  <6 <12 <25 <50 <100 <250 ≥250 ms, max), lost taps (press+release pairs the receiver never
  saw, per button from transition counts between reports), presses while the link was down,
  link drops (+ last reason), RSSI histogram/min/avg/max.
- `lq reset`, `lq mon <s>` — one line a second:
  `lq N: rep R slow S dmax D lost L rssi MIN/AVG up U downs K`.
- Counters live in RAM: they survive unplugging the cable (battery), so an untethered session
  can be read after replugging.
- Limits: change detection uses the logical keys + a signature of the engine output, so a
  change split across report IDs, or noise below report resolution during a stall, can shift
  a delay origin; the physical press → scan time (0–10 ms) is not included.
- `probes/lq-run.py`: reset, monitor, phases spoken with `say`, per-phase table, CSV in
  `probes/out/`.

## Results

**2026-12-29, desk range** (receiver in the Windows PC `cpc` ~1 m away, controller on the Mac's
USB cable for the monitor; right stick circled + A tapped throughout; `lq-20261229-171800.csv`):

| phase | s | reports | delay ≥ 50 ms | worst | lost taps | RSSI min / avg | drops |
|---|---|---|---|---|---|---|---|
| clear | 89 | 7118 | 0 | 13 ms | 0 | −63 / −46 dBm | 0 |
| body between | 60 | 4268 | 0 | 12 ms | 0 | −63 / −53 dBm | 0 |

11803 of 11809 reports were delivered < 6 ms after the change. Blocking cost ~5–7 dB; with
BR sensitivity around −90 dBm there was ~25 dB left. Not reproduced at this range
(HYPOTHESES #38: need more info). Next: the setup where drops are seen.
