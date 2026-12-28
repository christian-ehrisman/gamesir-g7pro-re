# 20 — Stock IMU (LSM6DSV) processing and calibration — v2.55 static decode

**Status (2026-12-23, side analysis):** first full static pass over the stock gyro/accel path.
Before this, stock RE had only: chip ID (`0x0F = 0x71`, LSM6DSV16B-class at `0xD6`), the init
sequence at `0x1e0a394`, live axes/scale (HYPOTHESES #112/#113), and the clean-room custom
engine in `impl/g7pro-fw/src/core/g7_gyro.c`. The calibration record, calibration state machine,
still-bias tracking and stock fusion code below were **not** previously decoded or written up.

All addresses are vendor `pi32v2-objdump` VAs into
`binaries/g7pro-official/extracted/controller-v255/dec/app.bin`
(sha256 `aaa9b8f2…49c9`, base `0x1E000C0`), **not** the SLEIGH/Ghidra/Kuna addresses for `lb.z`.
Remember the decoder bug (§notes/06): `50 ee .. ..` is an 8-bit immediate in hardware/vendor
(`app.dis`), while SLEIGH/Kuna/pi32fw print 12 bits (e.g. `b[r4+173]` is `0xfa2d`, Kuna prints
`0x1038d`; `b[r4+175]` is `0xfa2f`, Kuna prints `0x1038f`). `app.dis` is authoritative.

## 1. Where the code lives

- `hw_i2c_task` entry `0x1e1299a` (created at `0x1e0dfec`, event `0x40012c`): wakes, calls
  `0x1e11eba` repeatedly. `0x1e11eba` is the whole IMU poll + calibration + output pipeline
  (~0x1400 bytes of code, 0x1e11eba..0x1e1299a).
- Sensor init/probe: `0x1e0a046(id)` dispatcher/table `0x1e0a06e`; LSM6DSV branch at
  `0x1e0a394` (same sequence already copied into `impl/g7pro-fw/src/target/g7_imu_target.c`).
- Boot EEPROM loader: big boot function containing `0x1e0cb80` (reads sensor record 0x1840,
  sensor calibration 0x1820, stick/trigger records, etc.).
- Calibration-combo detector: `0x1e12ebe`, called from `0x1e18656` (keyscan loop).
- Stock attitude/gyro-math: boot-RAM function `0x2004926` → VA `0x1e569ea`
  (called once per IMU sample at `0x1e126b2`).

## 2. Per-sample data path in `0x1e11eba`

1. **Read**: LSM6DSV id 2 (`b[0xfa2f] = 2`, `b[0xfa2d]` = sensor/I²C ready flag set by the
   probe helpers; id 0 = QMI8658 is the only id that gets the `*0x3d0/1000` scaling branch at
   `0x1e12620`, all ST/Bosch/ICM ids take the unscaled branch).
   - I²C read reg `0x22`, 12 bytes into `0x1037e` (state `r4 = 0xf980`, offset 2558).
   - Raw order is ST register order: bytes 0-1 GX, 2-3 GY, 4-5 GZ, 6-7 AX, 8-9 AY, 10-11 AZ.
   - Stored at RAM (interleaved fixed layout):
     - `0xfb74` AZ, `0xfb76` AX, `0xfb78` AY
     - `0xfb7a` GX, `0xfb7c` GZ, `0xfb7e` GY
2. **Calibration subtract** (`0x1e125d8..1e12618`), only if `b[0x1001c]` (cal-active) is 1:
   - `0xfb78 -= 0xfb84` (AY − AY offset)
   - `0xfb76 -= 0xfb86` (AX − (mean AX − 0x2000))
   - `0xfb74 -= 0xfb88` (AZ − AZ offset)
   - `0xfb7e -= 0xfb8a` (GY − GY offset)
   - `0xfb7c -= 0xfb8c` (GZ − GZ offset)
   - `0xfb7a -= 0xfb8e` (GX − GX offset)
   - **Note the 1 g convention:** the AX offset is stored as `mean(AX) − 0x2000`, so at rest
     after subtraction AX ≈ `0x2000` (8192), AY ≈ AZ ≈ 0. The fusion code scales accel by
     `0x39000000` = 1/8192, i.e. it treats **accel X as the gravity axis** and 1 g = 8192 LSB.
3. **Raw host-motion report buffer** (`0x1e12626..0x1e126a6`):
   - `0x10d08` is a 16-byte report/state block; bytes `0x10d09..0x10d14` are filled with the
     6 calibrated int16 values in order:
     `0x10d09 = GY, 0x10d0b = GZ, 0x10d0d = GX, 0x10d0f = AY, 0x10d11 = AX, 0x10d13 = AZ`.
   - They are copied into report builders (byte-swapped to LE words):
     - `0x1e5a186`: copies 12 B from `0x10d09` to `0x1029e` as
       `[AY, AX, AZ, GY, GZ, GX]` (6 × int16 LE), i.e. accel then gyro.
     - `0x1e5adbe` / `0x1e5b066`: another report path reads the same 12 B from `0x10d09`
       (and initialises/clears `0x10d08..`).
   - So stock sends the real calibrated 6-axis sample to the host (Switch/Android-style motion
     data / vendor report); it does **not** send the fused quaternion angles there.
4. **Fusion/attitude**: `0x1e126b2 call 0x2004926` with args
   `r0=AY`? (see note below) — actually passes the six calibrated readings to `0x1e569ea`
   (3 accel in r0/r1/r2 and 3 gyro in r3 + 2 stack args; caller order as loaded from
   `0xfb74..0xfb7e`).
5. **Still / bias tracking** runs before step 2 every sample (§4).

## 3. Stock factory calibration — EEPROM 0x1820

- **Record format** at EEPROM `0x1820`, 14 bytes = 6 × int16 LE offsets + magic `0x68 0x67`:
  order `[AY, AX−0x2000, AZ, GY, GZ, GX]`.
  Backup dump (`controller-eeprom-24c64-20261221.bin`, stock data, sha256 `afc0314d…5f3d`)
  content at `0x1820`:
  `22 00 63 00 f5 03 00 00 fe ff 00 00 68 67`
  → AY = **34**, AX−8192 = **99**, AZ = **1013**, GY = **0**, GZ = **−2**, GX = **0**.
  (AX rest ≈ 8291, AY ≈ 34, AZ ≈ 1013 on this unit's factory calibration; gyro offsets ≈ 0.)
- **Boot load** (`0x1e0cb80..0x1e0cc7a`): `eeprom_read(0x1820, scratch 0x1309c, 14)`;
  validates bytes at `0x1309c+12/+13 == 0x68,0x67`; if valid copies the six int16 to
  `0xfb84, 0xfb86, 0xfb88, 0xfb8a, 0xfb8c, 0xfb8e` and sets `b[0x1001c] = 1`
  (cal-active). If magic is wrong, offsets stay 0 and cal-active stays 0.
- **Persistence helper** `0x1e11d90`: copies `0xfb84..0xfb8f` (12 B) to staging buffer
  `0x1038c..0x10397`, writes magic `0x68 0x67` at `0x10398/0x10399`, then calls
  `0x1e0041c(cmd=1, addr=0x1820, buf=0x1038c, len=14, 0)` which enqueues a runtime message
  (via `0x1e003c6`) for the EEPROM writer. Called by `0x1e125d4` after the 260-sample
  calibration and by `0x1e12994` when still-bias tracking decides to update.

## 4. Stock calibration mode and runtime zeroing

### 4.1 Recalibration combo ("Enter Sensor Cal Mode!")

- Detector `0x1e12ebe` runs from the key scan loop (`0x1e18656`):
  - requires `b[0xfa2d] != 0` (sensor/I²C ready), `b[0xfa34] == 0` (cal FSM idle);
  - key combo: `(key1 & 0x640000) == 0x600000` → **key1 bits 22 (M) + 21 (ID16 extra button)
    held, bit 18 (Home) clear**;
  - holds a timer at `h[0xfb94]` (2 bytes, +1/tick); when it reaches **2000** (2 s at the
    keyscan tick), clears timer, sets `b[0xfa34] = 1`, logs **"Enter Sensor Cal Mode!"**
    (`0x1e25b50`).
- FSM in `0x1e11eba` (`b[0xfa34]`, switch at `0x1e1238c`):
  - **state 1**: wait until `key1 == 0` (all keys released); go to 2.
  - **state 2**: wait until `h[0xfb80] >= 2000` (2 s settle); go to 3.
  - **state 3**: go to 4; set `b[0x10000] = 1` (collect flag); clear `h[0xfb82]` (sample
    counter); zero six 32-bit accumulators `0x10004..0x10018`.
  - **state 4**: while `b[0x10000]` stays 1, every sample adds to the six accumulators:
    - acc0 += AY, acc1 += (AX − 0x2000), acc2 += AZ,
    - acc3 += GY, acc4 += GZ, acc5 += GX (signed raw values, before calibration subtract).
    - Counter `h[0xfb82]` increments each sample; after **260 samples** (`0x104`) it clears the
      flag/counter and computes each mean by signed division by 260. Stores means into
      `0xfb84..0xfb8e` (order above), logs `acc factory = %d %d %d` (`0x1e29c4a`) and
      `gyro factory = %d %d %d` (`0x1e29efa`), sets `b[0x1001c] = 1`, and calls
      `0x1e11d90` to persist EEPROM 0x1820. On next sample state 4 sees flag 0 → state 0.
  - So this is an **absolute factory-style recalibration of both accel and gyro** (not just
    bias): it re-derives the 1 g AX reference as part of the mean. The controller must be held
    still and level (same orientation as factory: X = gravity axis) for the 260 samples.

### 4.2 Continuous stillness / gyro-bias tracking

Runs whenever cal FSM is idle, cal-active (`b[0x1001c] == 1`) and the status byte
`b[0x11ab9] != 1` (`0x1e123d4..0x1e12438`, `0x1e12774..0x1e12998`):

- Start reference stored at `0xf960 = GY`, `0xf964 = GZ`, `0xf968 = GX`
  (from the current raw sample).
- Window sums at `0x101ec`, `0x101f0`, `0x101f4`; window count at `0x101f8`; initialized flag
  `b[0x101fc]`.
- Stillness: current raw gyro must stay within ±16 LSB on two axes and < 17 LSB on the third
  of the window start (≈ 1.1 °/s at 70 mdps/LSB). Any excursion > threshold → clears
  `h[0xf96c]`, resets/re-seeds the window.
- Global timer `h[0xf96c]` is incremented +2 per tick by the boot-RAM timer (`0x1e55c54`);
  the still-duration test is `(h[0xf96c] >> 4) >= 625`, i.e. `h[0xf96c] >= 10000` (5000 ticks).
- When the still window passes: average the three gyro sums (using the rounding `/10` helper
  `0x1e11d6a`, i.e. `(sum*10/count)` then `0x1e11d6a` → rounded integer mean), compare each
  average to the existing gyro offsets `0xfb8a/0xfb8c/0xfb8e`; if any changed by > 6 LSB, store
  the new gyro means and call `0x1e11d90` to re-persist the full 14-byte record to EEPROM 0x1820.
  Accel offsets are **not** touched by this runtime path.
- A separate status struct at `0x11ab9..0x11abb` (`b[0x11ab9]` 0/1/2, bits of `b[0x11aba]`)
  gates when this tracking and the 260-sample accumulator run; it is also used by the report
  pipeline (`0x1e572ac..`) and boot init (`0x1e009d0..0x1e00a90`). Not fully decoded yet.

## 5. Stock attitude fusion (`0x1e569ea`)

- Called every sample from `0x1e11eba` (`0x1e126b2`) with the 6 calibrated values.
- Accumulates the 6 values into six 32-bit sums at `0x10024..0x10038` when action outputs
  `b[0xfa2b]` / `b[0xfa2c]` are non-zero (these are the two generic "action descriptor"
  results at profile `+0x19c/+0x1be`, evaluated by `0x1e1b7e4`; default descriptors are type 0
  → outputs 0 → the accumulation/action branch is skipped).
- Uses soft floats (helper at `0x1e56998` etc.) and does:
  - accel raw → g (`×1/8192`; constants `0x39000000` = 2^-13, `0x411ce80a`),
  - gyro raw → angular rate (const `0x3c23d70a` = 0.01? / scaling `0x3f59999a`, etc.), and
  - a quaternion/rotation-matrix complementary filter (accel normalisation, cross-product
    correction, gyro integration; sin/cos/atan2 via `0x1c74…` maths helpers), then converts to
    three smoothed Euler-style angles in floats at `0x10324..0x1032c` (`r4+0x9a4`) with a
    low-pass blend (constants 0.6 / 0.3, `0x3ecccccc`/`0x3f19999a`), copies them to
    `0x10604..0x1060c` and sets flag `b[0x10612]=1`.
- Those floats feed the action/curve evaluator `0x1e1b7e4` (`0x1e1c110..0x1e1c170` reads
  either `0x10040`/`0x1003c` or `0x10604` angles and converts to fixed point), i.e. stock's
  motion/tilt-driven action logic; and `0x1e11dea` converts another precomputed set
  (`0x10040..0x10048`, flag `b[0x1003c]`) back into `0x10324`/`0x10604`.
- This is a full 6-axis orientation pipeline, not a simple gyro-to-mouse curve. Exact constants
  of every fusion step and the higher-level meaning of `0xfa2b/0xfa2c` action outputs are
  still open (next pass if wanted).

## 6. What this means for the custom gyro feel

- Our custom `g7_gyro.c` was written independently; **it does not copy stock's fusion or its
  calibration math**. Stock does **not** have an accel curve / mouse output in this IMU path;
  its only gyro-derived numeric outputs are the calibrated raw 6-axis report values and the
  fused Euler angles feeding the action engine. So there is no hidden stock "gyro mouse"
  acceleration curve to recover — the stock-feel gap is likely the host-side raw motion
  reporting/smoothing, or whatever the stock action/Euler path does in the stock Android/Switch
  report modes.
- Stock's calibration behavior is now clear: factory offsets in EEPROM 0x1820 (6 int16 +
  0x68 0x67), 2 s combo M+ID16 recalibration averaging 260 samples, and 5 s-of-stillness gyro
  bias tracking that only touches the three gyro offsets. If we want our custom firmware to
  mimic stock calibration instead of our own bias learner, this is the exact recipe.

## 7. Open items

1. Exact tick period of `hw_i2c_task` (event `0x40012c`) → real sample rate; and of the key
   scan loop (so 2000-tick waits = 2 s; boot timer +2/tick).
2. Decode the fusion math constants completely (`0x1e569ea`) and the `0xfa2b/0xfa2c` action
   outputs (which stock profile options enable the tilt/gyro action path).
3. Map the two host-report paths (`0x1029e` and builder at `0x1e5adbe`) to stock modes
   (Switch/Android/vendor) and confirm report rates/scale.
4. Decode `0x11ab9..0x11abf` status struct semantics (`0x1e572ac` report pipeline consumer).
5. Confirm the physical identity of key1 bit21 (ID16) used for the recalibration combo on a
   live stock unit.
