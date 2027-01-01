# 22 — Power, sleep and battery (2026-12-25)

**Status: built, flashed and running. Battery reading works on USB and on battery. Soft-off and
Home wake work live (pad-latch fix flashed 2026-12-25). 5 V plug-in wake not yet confirmed. No
firmware control of charging (below, "Charging").**

Code: `include/g7_power.h` + `src/core/g7_power.c` (policy, host-tested `tests/test_power.c`),
`src/target/g7_power_target.c` (glue, CDC `pwr`), `src/sdk_bt/g7_softoff.c` (SDK soft-off, wake
sources, PMU ADC). Values: notes/16 "Power and battery".

## Stock v2.55 facts (disassembly `$TMPDIR/opencode/stock-app.dis`, base 0x1E000C0)

- **wakeup_param** at XIP 0x1E2D930 (older SDK, 4-byte port records {pullup, edge, attr, iomap}):
  - port[4] `{1,1,2,0x3d}`: USB D+ (IO_PORT_DP), pull-up, falling edge;
  - port[5] `{1,1,2,0x1b}`: PB11 = Home, pull-up, falling;
  - port[6] `{0,1,2,0x23}`: PC03 falling; port[7] `{0,0,2,0x23}`: PC03 rising;
  - charge 0x1e265f4, sub 0x1e265f5.
- **PC3 = 5 V detect.** 0x1e05fe0 reads PORTC IN (0x1e5084) bit 3; high → logs
  "wire power param set". Live: ext5v=1 on USB. (PC3 is also the SPI1 MISO slot of the LED
  IOMAP group, unused there.)
- **Idle off:** 0x1e12c8e, profile byte × 60000 ms (0 = never). Sleep dispatcher near 0x1e17940
  ("connect enter sleep"). Sleep teardown 0x1e0b4d8 closes the motors ("motro port close").
- **Battery:** VBAT through the PMU mux channel 0x50000F (AD_CH_VBAT = ¼ VBAT), scaled with the
  bandgap (VBG centre 1168 mV ± trim × 3.2), as the SDK's adc_get_voltage. Stock logs the raw
  `vbat_adc_value`; at boot it trims WVDD ≤ 700 mV and raises VDDIOM if VDDIO < 3400 mV. Percent
  byte at RAM 0xB8A0 → status levels with steps at 40/60/80 %.

## Our implementation

- **Wake sources** (g7_softoff.c): Home PB11 falling (pull-up) and PC03 rising (5 V plugged in).
  Unlike stock, no wake on PC03 falling or USB D+ (unplugging should not turn the pad on).
- **Soft-off:** `power_wakeup_init`, clear P3_WKUP_CPND, `power_set_soft_poweroff`. The library
  needs `chg_reg_set` and `charge_check_wakeup_is_set_ok` (copied from SDK charge.c). Its one
  indirect call is null-checked; its `syscfg_write` goes to our RAM-only wrapper (never flash).
  `.vir_rtc` must be in .bss (linker script) or the image grows to 31 MB.
- **Off sequence** (g7_power_target.c): stop sending reports → `g7_bt_halt()` (disconnect, page
  and scans off, re-sent every 200 ms up to 1.5 s) → 1 s settle → LEDs off, motors off, IMU sleep,
  sticks unpowered (UT2 off, PA6 low), PLED off → soft-off.
- **Policy** (g7_power.c): idle off while connected (10 min), no host 5 min, Home held alone 5 s
  then released (only once Home was up since boot: holding Home to turn the pad on used to
  switch it straight off again, 2026-12-29), critical battery 30 s. Kept on while 5 V, the CDC port is open, or trigger
  calibration runs. LED ring: dark when the Home off is armed, amber BT pattern when low.
- **Power-on by Home** (user rule 2026-12-29, HYPOTHESES #40): a wake by Home alone (`wk@boot`
  has 0x02, not 0x04, not 0xff) turns the pad on only once Home has been held 2 s, counted from
  boot (the loop runs ~0.2 s after the press). The ring is solid amber from the first loop tick
  while it waits (the LED ring starts early only on this path), then shows the normal pattern.
  Let go earlier, or a tap that ended before the scan saw it (500 ms), and it goes straight back
  to soft-off (`power: off now (Home let go before 2 s)`): BT has not started, so there is no
  disconnect step. A 5 V wake, a cold/pinhole boot and every reset turn on at once. Every
  deliberate off (this one included) clears the crash-loop guard's run counter, so quick
  wake-and-off cycles never count as unstable boots.
- **CDC:** `pwr` (3 lines), `pwr hist` (32 samples, one per 10 s), `pwr off`, `pwr idle <min>`,
  `pwr dly <0-15>`.

## Measured

| when | vbg | vbat | LDO5V | VBAT mV | note |
|---|---|---|---|---|---|
| 2026-12-25 first boot, USB | 420 | 488 | 102 | 5577 | fed from the USB rail (power path) |
| 2026-12-25 18:31, USB | 407 | 411 | 0 | 4847 | after the rumble flash; filter 4888 |
| 2026-12-25 20:36, battery (USB-C out ~45 s) | 407 | 351 | 0 | 4140 | 5 samples, all equal; ext 1→0→1 seen; USB before/after 4800–4883 |

The VBAT pin on USB follows the charger/USB rail, so it is not the cell voltage while plugged
in. Low/critical are ignored with 5 V present. On battery it reads the cell: 4140 mV, steady, a
nearly full 1-cell Li-ion (HYPOTHESES proved). One raw step is ~12 mV.

## Soft-off live test 1 (2026-12-25 20:41, build without the latch release)

- Home held 5 s on battery: ring dark, off on release; the dongle logged the disconnect
  (reason 0x13, remote user terminated) 7 s after the unplug.
- Home press ~10–20 s later: the chip **did** wake (boot at ~20:42:06, `wk@boot=02` = wake port 1 =
  Home), but came up dead: ring dark, no BT link, `pwr` vbg = vbat = 0, EEPROM absent
  (`iic` status 3), key bits flapping 0 ↔ 0x01000111 every 10 ms.
- GPIO config registers (out/dir/die/pu/pd) were identical to a good boot; CDC `reset`
  (`p33_soft_reset`, a PMU-domain reset) fixed everything.
- Cause (cpu.a IR, power_hw.c / power_wakeup.c): `power_set_soft_poweroff` writes
  **P3_ANA_LAT (0xAF) = 0xFF** (pad/analog latch) before the off loop; the only code that writes
  0 there is `power_wakeup_init()`, which the SDK calls at board init on every boot. Our boot
  called it only right before soft-off, so after a wake every pad stayed frozen. The P33 domain
  survives the wake (and any non-PMU reset).
- Side effect: the early Home+Options UBOOT combo check (`g7_board_isp_combo`) cannot read the
  keys after a soft-off wake either, so the update-mode combo needs a pinhole (hard) off first
  on that build.
- Fix: `p33_tx_1byte(P3_ANA_LAT, 0)` right after `port_init()` in `g7_setup_arch`
  (app_main.c), before the combo check. 0 is the power-on value, so other boots are unchanged.

## Soft-off live test 2 (2026-12-25 21:39, latch release flashed)

- Home held → off; Home press → **woke healthy**: `wk@boot=02`, ring lit, battery 4151 mV
  (on battery), EEPROM present, keys clean, LEDs sending. BT connected 5.1 s after boot to the
  Mac role (mode switch read host), then the switch read dongle at 65 s and it moved there in
  1.4 s (probably the switch moved by hand).
- Second Home-hold did not arm: the back button ID31 (raw bit 9) was held through every Home
  hold (the grip), and the one hold without it was let go at 4.6 s. The back buttons no longer
  cancel the hold (notes/16). 5 V wake not reached.

## Charging (2026-12-26)

User wish: in the middle (USB-only) position charge at most once per plug-in, only below 90 %,
then not again until unplugged and replugged. **Dropped by the user 2026-12-26** ("forget the
charging limit"): the charger chip decides; the pad is not opened for it. Why it can't be done:
**no firmware control of the charger found:**

- The chip's own charger is not used: its LDO5V input reads 0 on USB (`pwr` ldo5v=0 every
  sample), and the VBAT pin reads the USB rail (~4.8 V, a diode drop under 5 V) instead of the
  cell. So a separate charger chip charges the cell whenever 5 V is present, with a power path
  feeding the MCU.
- Stock v2.55 has no charge-enable output. Its "charge" strings mean "5 V present": "wire pc
  start charge mode" (0x1e17ce6) only sets state byte 0xF928 = 6 and logs; "wire … no charge
  enter sleep" is the off-unless-plugged-in rule. PA8 is the pedestal (dock) detect ("pedestal
  status change", 0x1e14500), not a charger status pin. PD5 (output low in stock init) is not
  bonded on this package (notes/07).
- The cell cannot be measured while plugged in (VBAT = rail), so "below 90 %" is not knowable on
  USB either; only the last on-battery reading before the plug.
- To do it in firmware we would need a charger enable pin wired to the MCU: open the pad, identify
  the charger chip and trace its CE/EN (or PROG) pin. Typical 1-cell linear chargers already stop
  at full (C/10) and restart only below a recharge threshold (~4.05 V), which is close to the
  wish; the actual part is not yet identified.

## Middle-position test (2026-12-26 10:03–10:12)

- dongle → middle on USB: restart, `bt: switch in the middle … not started`; unplug → off; Home →
  stayed off (wakes, goes straight off). The following wake was `wk@boot=02` (Home) with ext=0 for
  its first 228 s, with the switch back on dongle: BT autostarted, connected 5.3 s after the wake.
  The cable went back in at 228 s. **So the 5 V plug-in wake is still not confirmed:** no boot
  with `wk@boot=04` has been logged yet.

## Open

- Soft-off live: Home hold → off; Home → wake; 5 V plug → wake; RAM is lost, so it boots
  normally (boot log `power: boot wkup_pnd=…`).
- Host battery level (HID battery strength / BT battery service): not done; it changes the
  descriptor.
