# 24 — Operating modes and the rear switch (2026-12-26)

**Goal (user, 2026-12-26):** "reliable control toggling of the device using the middle [position]
like it was stock, more or less." Ring rule (user): solid white = connected, blinking = not
connected / connecting, off = off, amber = something wrong (notes/17).

## Stock v2.55 behaviour (disassembly `$TMPDIR/opencode/stock-app.dis`, strings from the
decrypted app `$TMPDIR/opencode/g7pkg_dec/app.bin`)

- **Every switch change is a restart.** 0x1e18284..: the switch ADC (h[0x55e]) is classified into
  modes 1/2/3, debounced (counter [0x17e] += 2 up to 100), then logged "switch mode change=%x"
  (0x1e182f2). From a wireless mode (2/3): BT disconnect (0x1e0ef80), 50 ms wait (0x1e0606e(50)),
  soft reset (0x1e09566). From mode 1: 0x1e0621e() decides sleep event 0xe or soft reset.
- **One power-on decision** then picks the mode (strings, `[JOYPADTASK]`):
  - wired: "wire pc power on have charge" → USB gamepad; "wire pc power on no charge" → "wire pc
    no charge enter sleep" (off unless plugged in); "wire pc wait usb connect over time sleep" /
    "wire pc start charge mode" (no USB host: charge only).
  - wireless: "wireless power on no charge start bt connect"; "wireless power on have charge no bt
    run" + "wireless chagre no bt run press ps key reconnect" (plugged in: charge only, Home
    connects); "STATUS_WIRELESS_MODE_CHARGE_NO_BT_RUN remove usb 5v enter sleep" (unplugged
    there: off); "wireless power on have charge run bt reconnect" (Home power-on while plugged).
- Stock "charge" means "5 V present"; no charger control (notes/22).

## Implemented (flashed 2026-12-26 11:5x; `include/g7_mode.h`, `src/core/g7_mode.c`, app_main.c)

Live on the controller since 12:5x: this, plus the receiver-page role-switch fix (notes/21),
built `G7_WIRED_HID=0` (no cable gamepad yet); slot sha256 `fecb6ae8…586b`.

| switch | cable | how it booted | mode | radio | ring | then |
|---|---|---|---|---|---|---|
| middle | in | any | WIRED | never | solid once a host opened the cable gamepad; blink while waiting; dark after 15 s without one (`G7_WIRED_HID=0` builds have no gamepad: blink → dark) | unplug → off after 1 s |
| middle | out | any | WIRED | never | — | off after 1 s (Home wakes, goes off again) |
| side | out | any | WIRELESS | starts, pages | blink → solid | Home-hold 5 s → off; idle timers |
| side | in | plug-in wake (wk 0x04), or restarted by a move out of the middle | CHARGE | off | dark | Home → WIRELESS; unplug → off after 1 s |
| side | in | Home wake, flash/console/WDT reset | WIRELESS | starts | blink → solid | |

- A **settled** move into or out of the middle (500 ms, `G7_SW_SETTLE_MS`, so dongle ↔ BT
  passing the middle does nothing) restarts: BT disconnect first if up (re-sent every 200 ms, up
  to 1.5 s; the host sees reason 0x13), ring off, `p33_soft_reset`, flag `G7_MODE_RESTART_MAGIC`
  in `.g7_noinit`. Moves between the two sides switch the BT role at runtime (no restart).
- Restarts happen only after guard-stable: a restart before it would count toward the
  crash-loop guard (three unstable boots enter UBOOT). Before guard-stable the decision simply
  uses where the switch is by then.
- The middle never touches BT state (no role change, so no "dropping link of the other role"
  page during a pass-through); every BT start path is refused in the middle at the start site.
- Wake register at boot (HYPOTHESES): 0xff = not a wake (soft/flash reset), 0x02 = Home, 0x06 =
  plug-in (5 V bit 0x04 + a Home bit). `rst_src` is 0x40 for all of them.

## Unattended test harness

- CDC `pwr sw dongle|mid|bt|auto`: simulated switch position (kept in `.g7_noinit` across up to 6
  restarts; moving the real switch ends it; power-off clears it). `pwr home`: a Home press for the
  mode logic only.
- `probes/g7_modecycle.py --cycles N`: dongle side connected → `pwr sw mid` (WIRED) → `pwr sw
  dongle` (CHARGE) → `pwr home` → time until the receiver reports HID up. Log
  `$TMPDIR/opencode/modecycle*.log`.
- First run (1 cycle): WIRED 4.8 s after the command (0.5 s settle + 0.2 s disconnect + restart +
  3.2 s guard), dongle disconnect reason 0x13, CHARGE 4.6 s, connect 3.78 s after Home, no drops.
- **25-cycle run (2026-12-26, `modecycle25.log`): 25/25 complete.** Every cycle WIRED 4.8 s,
  disconnect 0x13, CHARGE 4.6 s. Connect after Home: min 2.83 s, median 3.29 s, max 6.02 s.
  One link drop in 25 connects (cycle 4: Role Change status 0x35, then supervision timeout 0x08,
  re-page recovered; connect 6.02 s): the notes/21 role-switch flake, about 1 in 20 here.

## Wired gamepad in the middle (built 2026-12-26, NOT flashed yet)

Written, `preflight-flash` PASS (all host tests, both emulator runs incl. the Home+Options ISP
combo, ELF invariants, image roundtrip); slot sha256 `4e2f2411…2214`. Held back from flashing
because it touches the USB bring-up (recovery-path rule): needs an independent recovery route
confirmed first (Pico `info`), then `dev-cycle`, then CDC `boot` verified live.

- `src/sdk_usb/g7_usb_hid.c` (from the receiver's `dg_usb.c`, without its vendor collection):
  one HID interface, the unified descriptor (gamepad 1, consumer 2, keyboard 3, mouse 9: the
  same bytes as over BT), IN endpoint 2, 1 ms; gamepad newest-wins + ordered event queue,
  2 ms `usr_timer` pump, stale-report flush; SET_REPORT report 3 ≥ 5 B → `g7_rumble_post`
  (host rumble, as over BT). `usbhid` console command for counters.
- USB class mask now HID | CDC (preinclude): compiles the class in and adds 64 B to the DMA
  pool. Boot still calls `usb_device_mode(0, CDC_CLASS)`: same descriptor bytes (PID 0x01AB),
  same sequence. Only in WIRED mode does `g7_mode_decide` set `g7_usb_want_hid`; the **log
  task** (the only CDC writer) re-enumerates: `usb_device_mode(0,0)` (150 ms), `usb_sie_close`,
  300 ms detached, `usb_device_mode(0, HID|CDC)` with PID **0x01AD**, class EF/02/01, product
  "G7 Pro"; re-attaches the console RX handler (the CDC handle is new). HID becomes interface
  0, CDC 1–2 (same order as the receiver), so the macOS port name may change: tools glob
  `/dev/cu.usbmodemG7PRO*`.
- SDK endpoint-register helpers set the MUSB index themselves with interrupts off (checked in
  the linked code), so the timer-side HID sends do not disturb the log task's CDC writes.
- Reports: in WIRED the app_core loop sends the same encoded reports to `g7_usb_hid_report`
  (BT path unchanged). `hidtest <rid>` works on the cable too.
- Ring in WIRED: solid once the host opened the gamepad, blink while waiting, dark after 15 s
  without a host (a charger; stock sleeps there, notes/16).
- Undo without tools: move the switch out of the middle (restart → CDC only), or unplug.
- Build switch: `G7_WIRED_HID` (env or make variable; **default 0 until the first verified wired flash**, then 1). 0 compiles it out: CDC-only USB
  exactly as before (DMA pool 0x10c, no HID class code; WIRED mode then has no gamepad). Written
  to `build/g7_build_cfg.h` so a change rebuilds the USB units. Used to flash other work while
  the wired build waits: `G7_WIRED_HID=0 scripts/g7.sh dev-cycle ...`.
- Test after flashing: `uv run probes/g7_modecycle.py --wired --cycles 5` (re-enumeration,
  `hidutil` lists 3537:01AD, reports collected with no stale flushes, console back).

## Plan (next)

1. Flash the wired gamepad (above) once Pico `info` passes; run the `--wired` cycle test; then
   the user checks it in a game/gamepad tester (macOS may show the Keyboard Setup Assistant once
   for the new PID: the descriptor has a keyboard collection; close it).
2. Middle on a charger: ring dark after 15 s (built with step 1); check with a wall charger.
3. Faster wired start: the gamepad appears ~4 s after power-on (decision at guard-stable +
   re-enumeration); stock is likely quicker. Only if it bothers the user.
4. Physical checks (user): plug-in wake on a side → dark, Home → connects; unplug in CHARGE → off;
   Home-hold off; dongle replug reconnect (4.1).
5. ~~Role-switch failure~~ fixed 2026-12-26 (notes/21): receiver pages without the role-switch
   feature, 43/43 connects, 0 drops, connect median 3.17 s. What is left of the ~3 s after Home:
   ~1.7 s BT stack start (btstart rc at +1.7 s) + page 0.3-2.3 s (page-train search).
