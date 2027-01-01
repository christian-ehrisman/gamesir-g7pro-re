# To do

Open items, most useful first. Add new ones here; move finished ones to the note that
records the result (and delete them here).

## Workbench

- [ ] **App manifest** so Chrome/Edge offer "Install" and the workbench opens in its own window
  (hosted copy https://christian-ehrisman.github.io/gamesir-g7pro-re/ and local `scripts/g7.sh ui`):
  `manifest.webmanifest` + icons, linked from `index.html`, added to the Pages workflow's site
  files and to `scripts/g7-ui-cpc.sh` FILES.
- [ ] **First connect from the hosted page** (Mac Chrome and Windows Edge): Connect, settings
  load, Firmware page status. Only one tab/app can hold the controller's port.
- [ ] **Show and edit what the firmware can already do:** shift buttons that also send their own
  key while held (dual-role / own-layer) are set by `g7-config` but not shown on the page.
- [ ] Split `tools/g7-workbench/index.html` (~4,000 lines).

## Firmware: never tested live

- [ ] Wired USB gamepad mode (`G7_WIRED_HID`, `impl/g7pro-fw/Makefile`).

## Measurements (saved 2026-12-31; nothing here was ever measured)

- [ ] **CPU load and free RAM:** CDC command with an idle-task counter (% busy per 10 ms tick)
  and the heap's current and lowest-ever free bytes.
- [ ] **End-to-end BT delay to the Mac:** controller on USB (CDC) and BT at once; firmware
  stamps each press on CDC, a Mac probe compares with the BT HID report's arrival.
- [ ] **Battery life:** log VBAT over a long unplugged session (extend `pwr hist`, today
  32 samples × 10 s) to get hours per charge.

## Small fixes and cleanup

- [ ] Reword "Shift N turned on" (`tools/g7-config/g7-config.js`, `case 'layer'`).
- [ ] Remove the unused legacy `impl/g7pro-fw/src/core/g7_engine.c`.
- [ ] `g7-config` talking to the controller from Windows.

## Mac Bluetooth: gamepad over BLE (notes/29, Plan 1)

- Keep the LE pairing across power-off/reflash (today RAM-only: each reflash needs Forget + Connect
  on the Mac). Needs an EEPROM home inside the allowed ranges and a syscfg mirror for the LE
  bond items.
- Rumble on LE with peripheral latency 44 (7.5 ms x 45 = 337 ms): host output may wait that long
  when the controller is idle; measure, and check whether the LL can listen every event anyway.
- Production Plan 1: LE starts with BT mode (not only CDC `ble start`), gamepad collection off the
  Classic descriptor on the Mac, identity choice (Vizier vs Xbox Elite/Series PnP for Paddle 1-4
  and rumble), mouse Appearance 0x03C2 kept for the 7.5 ms interval.
- **Next (new thread): the ~40 ms p99 report gaps over Mac Classic BT** (notes/30 "Next" 4). At
  ~196 reports/s 1 % of gaps ≥ ~40 ms ≈ two stalls per second while gyro aiming; seen at every
  poll, loop period and clock (24 and 48 MHz), so not the controller's pass time. Bench: CDC
  `loop bench 1` + `$TMPDIR/hid_rate 3537 1022 12 7 9 "Bluetooth"` (`probes/hid_rate.m`); let the
  link settle >5 s after a reconnect. First tests: `lq` retransmit/delivery counters during a
  bench (retransmit bursts = RF, e.g. Wi-Fi on the same channels); one run with Handoff and AirDrop
  off on the Mac (its LE scanning) and other BT devices disconnected; whether the controller page/
  inquiry scans while connected.
- App loop speed (notes/30 "Next"; 48 MHz done and 6-slot poll tested without gain 2027-01-01):
  interrupt-driven I²C so the FIFO drain overlaps the rest of the pass (optional, ~15 %). Blocking
  LE send 1.3-2.65 ms (LE build) still open. Not pursued (user decision 2027-01-01, limited
  returns): profiling the ~2.4 ms of BT-stack CPU per Classic report (notes/30 "Next" 3).
  Battery cost of 48 MHz + the 4 ms loop while connected: measure with `pwr hist`.
- CDC `stick` (plain status) printed nothing 4 times in a row on 2027-01-01 (~100–190 s uptime,
  right after a bench), then worked 6/6 after a 64 ms USB console jam at 211 s; `stick x`, `clk`,
  `trig` answered meanwhile. Not reproduced since; watch for it.
