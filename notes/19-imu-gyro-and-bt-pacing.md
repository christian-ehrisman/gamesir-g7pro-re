# 19 — IMU, custom gyro engine, and BT report pacing

Stock IMU decode (calibration record, stock pipeline) is in notes/20. Values that compensate for
physical reality are in notes/16 §4b.

## IMU

- ST LSM6DSV16B-class, WHO_AM_I `0x71`, I²C 8-bit address `0xD6`, same bus as the EEPROM
  (`g7_imu_read/_write`, bus lock, refuses EEPROM addresses). Stock sensor record id 2.
- Init copied from stock v2.55 (`0x1e0a394`): CTRL3 BOOT, SW_RESET, BDU; CTRL4=0x02; CTRL2=0x08;
  CTRL6=0x04 (±2000 dps, 70 mdps/LSB); CTRL1=0x08; CTRL8=0x01 (±4 g, ~8192 LSB/g).
  **Settled 2027-01-01:** ODR code 0x08 is **480 Hz** (ST `lsm6dsv16b_reg.h`: GY/XL_ODR_AT_480Hz
  = 0x8, 960 Hz = 0x9). Measured: the gyro FIFO fills at 476 samples/s = 480 Hz × FREQ_FINE −4
  (notes/30). No register change.
- Output: 12 bytes from `0x22`: GX GY GZ AX AY AZ (int16 LE). Stock reads the same order
  (notes/20 §2, labels match ST axes 1:1).
- Sampled once per app_core tick (10 ms OS tick), latest sample only.

## Axes and user frame (measured 2026-12-22)

- Gyro X ≈ face normal, Y = pitch axis, Z = front-back axis; at rest flat, accel X ≈ +1 g.
  Accel Z is mirrored against the gyro.
- User frame: yaw right = −gx, nose up = +gy, roll right = −gz (a natural left/right sweep of a
  held pad is mostly gz, same sign as gx), up vector = (ax, ay, −az).

## Gyro engine (`src/core/g7_gyro.c`, host-tested, integer only)

- Bias: factory seed from EEPROM 0x1820 (read-only), then a 1 s stillness learner (first window
  replaces a factory seed in full; afterwards only drift ≤ 0.7 °/s, EMA ¼); `imu zero` = 3 s.
- Space 0 "WORLD (YAW+ROLL)", default since 2026-12-23: horizontal = |(yaw, roll)| with the sign
  of yaw+roll, scaled by (yaw+roll)/(|yaw|+|roll|) so opposing twists fade to 0. Gain 1 for any
  same-sign mix, whatever the grip. Space 3 = player space (Jibb Smart, was space 0): turn about
  gravity from yaw/roll, ×1.41 relax, capped at √(yaw²+roll²). Plain yaw+roll overcounted
  horizontal by up to 1.4×.
- MOUSE: p1 sensitivity (counts/° = p1·0.4), p2 % boost reached linearly at p5 °/s (default 80),
  p3 tightening (gain ∝ speed below p3/10 °/s), p4 % Y ratio, p6 soft tiered smoothing (40 ms
  average below p6/20 °/s, raw above p6/10). Defaults 25/20/6/75/80/15 (2026-12-23 retune:
  the old subtractive gate + 4.5× ramp "started too slow, ramped too much").
- STICK and DPAD modes: see `include/g7_gyro.h`.
- Blob v2 gyro block: 12 B per profile, bytes 9/10 = p5/p6 (notes/18).

## macOS HID findings

- Physical Min/Max are global HID items: the mouse X/Y inherited the gamepad's 0..255 (fixed).
- macOS drops pointer motion from a device whose first top-level collection is GamePad. Mouse
  collection first → cursor moves; macOS still lists the gamepad (GameControllerType 1).
- macOS caches the descriptor: after a descriptor change, `blueutil --unpair/--pair/--connect`
  (pair prints error 0x02, connect succeeds). The same re-pair is the reliable way back after a
  `blueutil --disconnect` (neither side reconnects on its own after that).
- Why GamePad-first drops the pointer (IOHIDFamily `IOHIDEventDriver::parseGameControllerElement`):
  `_gameController.capable` is cumulative, so once one game-controller element is parsed every
  later Generic Desktop/Button element (the mouse's X/Y/buttons too) is claimed as game
  controller. It is element order, not PrimaryUsage, that matters.

## Moonlight / SDL3 on macOS over BT (2026-12-28, in progress)

- Old layout (mouse first): PrimaryUsage 1/2, and SDL3's IOKit backend (`SDL_iokitjoystick.c`
  `GetDeviceInfo`) keeps only Joystick/GamePad/MultiAxis primaries, so Moonlight saw nothing.
- Fix in firmware (flashed 2026-12-28, slot sha256 `801e8ed9…0a64`): the BT descriptor
  `g7_hid_desc_bt` = empty `05 01 09 05 A1 01 C0` GamePad collection + the unchanged unified
  descriptor (254 B; the SDK's SDP builder writes a one-byte length `25 xx`, read back from RAM).
  The receiver and the wired build keep `g7_hid_desc_unified`. Now PrimaryUsage 1/5, pairs
  {1/5, 1/2, 1/1, 1/6, 12/1}. An empty Multi-axis (1/8) first collection also worked, but SDL then
  matched the device twice (once per usage class) and listed two joysticks.
- Remaining block: macOS's driver labels the device a game controller
  (`GameControllerSupport=Yes`, category `mfi`, `GameControllerPointer`), so
  `[GCController supportsHIDDevice:]` says yes and SDL's IOKit backend skips it
  (`JoystickAlreadyKnown` → `IOS_SupportedHIDDevice`), but gamecontrollerd never vends it
  (`GameControllerSupportedHIDDevice=No`; GCController lists 0 even in an app bundle). With
  `SDL_JOYSTICK_MFI=0` SDL lists it once: `03004535373500002210000055020000`, 9 axes,
  1049 buttons (consumer array 0..0x3FF counts as buttons), 1 hat.
- Firmware-only ways out rejected: a Multi-axis gamepad collection would turn the pad's buttons
  into pointer buttons (unclaimed Button elements go to the pointer); buttons above 14 do not help
  because the buttons are parsed before the axes.
- Tried and reverted 2026-12-29 (HYPOTHESES #32): all pad inputs No Preferred, pad buttons in a
  Consumer-page collection, triggers as Simulation Brake/Accelerator, no keyboard LED output.
  macOS dropped GameControllerType/Support and SDL listed the pad without `SDL_JOYSTICK_MFI=0`,
  but the face buttons became mouse clicks. The pad is driven by the closed DriverKit
  `AppleUserHIDEventDriver` (dext `com.apple.AppleUserHIDDrivers`, user personality probe score 1
  beats the kernel "HID Game Controller Pointing Driver"), and it sends every Button-page element
  it does not claim as game controller to the pointer, Consumer ancestor or not (the public
  IOHIDFamily-1633 `IOUserHIDEventDriver.cpp` does the same and also makes absolute X/Y an
  absolute pointer). So on the Mac the pad's buttons are either an MFi game controller or mouse
  buttons. Side facts: any device with keyboard LED outputs gets `GameControllerType 0` (Apple's
  internal keyboard has it); a GamePad/Joystick usage pair plus GameControllerType is what the
  MFi personality in `AppleGameControllerPersonality.kext` matches.
- SDL never saw a button (2026-12-29, HYPOTHESES #33): the consumer array 0..0x3FF is 1024 IOKit
  elements, SDL counts each as a button (1049), and SDL 3.4's IOKit backend passes the button
  number to `SDL_SendJoystickButton(Uint8 button)`, so numbers wrap at 256 and the empty consumer
  slots overwrite the pad. The BT descriptor's consumer usages are now 0x6F..0xEA (253 B, same
  report): 149 buttons, measured A b1, B b3, X b5, Y b7, LB b9, RB b10, View b11, Menu b12,
  LS b13, RS b14 (then Home b15 … M b21 by the same rule). Calculator/browser media keys no
  longer work over BT; the dongle and USB keep 0..0x3FF.
- Mac setup (user choice, 2026-12-29): `scripts/mac-sdl-env.sh install` puts a LaunchAgent
  (`~/Library/LaunchAgents/local.g7pro.sdl-env.plist`) that runs `launchctl setenv` at login for
  `SDL_JOYSTICK_MFI=0` and `SDL_GAMECONTROLLERCONFIG` (the measured map; GUID with name CRC 0,
  because macOS sometimes leaves the product name empty after pairing and SDL then reports
  `0x3537/0x1022` with CRC 0; SDL ignores the CRC only when the mapping has none). Apps must be
  started after it runs. `uninstall` removes it.
- Stale Moonlight map (2026-12-29, HYPOTHESES #44): after a re-pair macOS had the name, SDL
  built `03004535…` (CRC of "GameSir G7 Pro"), and Moonlight's saved `gcmapping` still held the
  old unverified candidate map for exactly that GUID (`a:b2,b:b5,…`). SDL prefers an exact CRC
  match, so ABXY were dead. Moonlight (`app/settings/mappingmanager.cpp`) keeps every map it was
  launched with. `scripts/mac-sdl-env.sh install` (or `moonlight-clean`) now deletes its saved
  maps for this pad with a non-zero CRC; the CRC-0 map then serves both GUIDs. A second
  newline-separated map in `launchctl setenv` does not work: `launchctl getenv` showed both
  lines, but Moonlight opened from the Dock had only the first in its environment.
- Native support is VID/PID-based only: `AppleGameControllerPersonality.kext` (Xbox, PlayStation,
  Switch, Luna, Steam Controller 2) and the signed MobileAsset
  `/System/Library/AssetsV2/com_apple_MobileAsset_GameController_DB1` (GameControllers-Custom and
  GameControllers-SDL bundles, matched on VendorID/ProductID/VersionNumber; GameSir only the X3,
  3537:0105). A generic HID pad becomes a GCController only by matching one of those.
- SDL index order (replayed from SDL's sort-by-usage, counts match SDL): axes a0 mouse X, a1 LX,
  a2 mouse Y, a3 LY, a4 LT (Z), a5 RX (Rx), a6 RY (Ry), a7 RT (Rz), a8 wheel; gamepad buttons
  usage 1..17 = b2 b5 b8 b11 b14 b16 b18 … b38 (A B X Y LB RB View Menu LS RS Home Share L4 R4 L5
  R5 M). Candidate mapping (not yet verified with presses):
  `03004535373500002210000055020000,GameSir G7 Pro (Bluetooth),a:b2,b:b5,x:b8,y:b11,leftshoulder:b14,rightshoulder:b16,back:b18,start:b20,leftstick:b22,rightstick:b24,guide:b26,misc1:b28,dpup:h0.1,dpright:h0.2,dpdown:h0.4,dpleft:h0.8,leftx:a1,lefty:a3,lefttrigger:a4,rightx:a5,righty:a6,righttrigger:a7,platform:Mac OS X,`
- Moonlight stores user mappings in QSettings `gcmapping` (`gcmapping.size`, `gcmapping.N.guid`,
  `gcmapping.N.mapping`; mapping = the string after the GUID) and saves any
  `SDL_GAMECONTROLLERCONFIG` mapping it is launched with. SDL hints come only from the
  environment, so `SDL_JOYSTICK_MFI=0` needs a launcher or a login `launchctl setenv`.
- Next: a Moonlight session to cpc over Mac BT with the login item active (the candidate mapping
  above is superseded by the one in `scripts/mac-sdl-env.sh`).

## BT report pacing (2026-12-23)

- Controller: one report per 10 ms tick, send→send-done < 3 ms, no sniff (diag in `bt`).
- Without a poll request the Mac (link master, active mode) polls the controller only every
  ~35 ms: PacketLogger shows reports arriving on air in clumps of ~3. Cursor updates at ~30 Hz.
- JieLi controller vendor hook `lmp_vendor_qos_interval_config(slots)` (btctrler.a `lmp.c`,
  found by reading the bitcode) makes the LMP layer send LMP_quality_of_service_req
  (opcode 42, N_BC 2) during link setup. With 8 slots (5 ms) the Mac accepts and reports arrive
  every 10 ms on air and in hidapi. Default since 2026-12-23; CDC `btqos <slots>` changes it
  for the next connection. Takes a few seconds after connecting to show.
- HCI trace: PacketLogger needs Apple's Bluetooth logging profile; CLI capture
  `sudo /Applications/PacketLogger.app/Contents/Resources/packetlogger convert -o x.pklg`,
  decode `packetlogger convert -i x.pklg -s -f nhdps`.
- Next: with even 10 ms delivery, the 10 ms app tick and the 100 Hz IMU sampling are the
  limits. Faster cadence needs a wake source other than the 10 ms OS tick.

## X-axis "acceleration wrong" (2026-12-23): root cause and fix

Recording (`imu rec 6000`, 60 s, 0 drops, replayed with `probes/gyro_replay.c`,
default MOUSE 25/20/6/75/80/15, WORLD):

- Grip at rest: up ≈ (4055, 2, −580) Q12, i.e. the controller is held nearly **face-up**
  (gravity almost along gyro X, only ~8° tilt).
- Horizontal sweeps are mostly **roll** (gz): fast ticks |roll| mean 112 °/s vs |yaw| 38 °/s,
  same sign 89 %.
- Player space projects the turn onto gravity: with up ≈ X, roll contributes only
  u_z ≈ 0.14 → ×1.41 relax ≈ 0.2. Result: during fast motion (> 50 °/s) the projection branch
  was active 81 % of the time and **mean X gain was 0.41 (range 0–1)**, varying with the
  yaw/roll mix. That is the "acceleration very wrong, especially X". Vertical (pitch) does not
  use gravity, matching "Y fine".
- So for this user/grip, horizontal must count roll as turning even though it is not rotation
  about gravity. Options when resuming: (a) LOCAL space = yaw+roll magnitude with the sign of
  the dominant axis (|ω_yaw,roll| like the old sum but without double counting), (b) a
  "Player space" variant that uses the *rest-grip* frame instead of gravity, (c) make the
  space selectable and default to (a). Re-run `gyro_replay` on `rec1.log`-style recordings to
  check gain ≈ 1 and constant before flashing.
- **Fixed (option a/c)**: space 0 is now yaw+roll (above); stored blobs keep byte 0, so they get
  it without a re-push; player space moved to 3. Replay of `probes/gyro-rec-20261223-rec1.log`
  (p2=p3=p6=0): engine X gain on fast ticks 0.41 ± 0.37 (player) -> **0.94 ± 0.18** (yaw+roll).
  X is ~2.3× what the user was used to: sensitivity may need retuning.
- Gravity gate (freeze > 100 °/s, slow 20–100 °/s, skip |a| off > 0.25 g) is flashed and
  host-tested; it only matters in the projection branch.
- Single-sample 100 Hz IMU reads replaced 2027-01-01 by draining the gyro FIFO every pass (all
  480 samples/s, mean rate over their exact span; notes/30). ODR question settled above.

## Tracking test, first run (2026-12-23, dongle, yaw+roll space, `scripts/g7.sh track`)
Result file `$TMPDIR/opencode/g7-track-20261223-201736.json` (cpd 10, ppd 20, raw Pointer Lock).
Settings must be pushed over Serial/CDC (Apply/Save). A WebHID-only workbench connection
changes nothing on the controller (first attempt: `imu ?` on_ticks=0).

| part | gain X | gain Y | lag ms | RMS ° | jitter °/s |
|---|---|---|---|---|---|
| hold 6 s | – | – | – | 0.56 (drift 2.6°) | 1.6 |
| h 45 °/s | 1.16 | – | 105 | 10.7 | 58 |
| h 120 °/s | 0.35 | – | 315 | 17.6 | 84 |
| v 45 °/s | – | 1.07 | 65 | 4.5 | 31 |
| circle 60 °/s | 0.86 | 1.02 | 160 | 12.8 | 52 |
| circle 120 °/s | 0.41 | 0.34 | 155 | 21.0 | 109 |
| flicks | – | – | – | overshoot 18 %, settle 650 ms | – |

- At 30–60 °/s, gain is ~1 on both axes (X 0.86–1.16, Y 1.02–1.07): sensitivity is in range.
- Cursor speed reaches 220–360 °/s, so nothing clamps output; the low gain at 120 °/s is
  the hand not keeping up. The 15° amplitude at 120 °/s reverses every 0.25 s (2 Hz),
  which is past human tracking bandwidth. That part does not measure the firmware.
- In h 45, cursor speed p90 is 101 °/s against a 44 °/s target: the motion is jerky, with
  overshoot and correction. This could be the hand or firmware stutter. The page alone
  cannot tell them apart; it needs hand rate (gyro) recorded alongside the cursor.
- User feedback on run 1: the cursor was smooth. The real problem was too much wrist rotation
  for the motions. Fix: raise MOUSE p1 (base sensitivity) from 2.5x (25 = 10 counts/°) to
  about 3.2x (32 = 12.8 counts/°) through the workbench slider, then Save. That is about
  22 % less hand rotation for the same cursor travel. The track page keeps cpd=10, so the
  same on-screen targets now need less hand motion.
- New default sequence keeps every sweep at about 0.5 Hz or less:
  `hold:0:6,h:45:12:20,h:90:12:30,v:45:12:20,v:90:12:30,c:60:15:25,c:90:15:30,f:0:15:20`.
- Track page settings (2026-12-23): sensitivity chips 2.5x/3.2x/4.0x (p1 25/32/40) and
  acceleration off/mild/strong (p2 0/20/50 at p5 80 °/s), plus whatever the controller
  has now. The page reaches the controller through the workbench tab over
  `BroadcastChannel('g7-track')` (`get` / `set` -> `cfg apply` RAM preview / `save` ->
  guarded commit). The workbench must hold Serial/CDC, with gyro mode MOUSE.
  Compare mode runs `cseq` (default `h:45:10:20,v:45:10:20,c:60:12:25,f:0:12:20`, about
  55 s) once per selected sensitivity × acceleration, in random order, with a ring-hold
  between rounds. It then shows one line per setting, puts the pre-test setting back,
  and offers Use this / Save. The JSON gains `plan`, `startSet`, and per-part `round`/`setting`.
