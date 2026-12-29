# 12 — G7 Pro Custom Firmware UI/UX & Transport Architecture Spec

> **2026-12-26 redesign (supersedes the look in §2–§3; transports, prompt HUD §6 and the config
> schema §7 still hold).** User feedback: too "hacker" (monospace, neon dark theme), too much
> developer data, and the page filled only about half the window (fixed card, 12 px base font,
> 112 px canvases, 282 px max-width SVG). The page is now a clean user tool:
> - Full-window grid (`.workbench` 100vh with named areas hud/top/main/foot, a 236 px sidebar,
>   a scrolling workspace) and canvases sized to their container (DPR-aware, redrawn on resize).
> - Light theme by default plus dark (`g7wb.theme`, toggle at top right; follows the system
>   preference until set). System sans font, 15 px base; monospace only for dev-only readouts.
> - Plain wording: "Controller (USB)" / "Live input" connect buttons, Saved / Not saved yet badges,
>   toasts, and "Save to controller" / "Discard changes".
> - **Developer mode** switch (sidebar, `g7wb.dev`, or `?dev=1`) shows the developer-only parts:
>   Gamepad API pill, report rate, write guard, HID inspector, EEPROM map, console input, raw
>   stick line and response curves (marked "Preview": not used by the firmware yet). Macros are a
>   normal page since 2026-12-28 (played by the firmware, blob v3, notes/18).
> - Buttons & keys: friendly button names and actions; grouped action chips. The Keyboard tab is a
>   key picker with QWERTY (TKL + nav, Mac/PC bottom row), "123 & symbols" (shifted symbols +
>   numpad), and Custom (the user's quick keys, localStorage `g7wb.customKeys`, added with ☆
>   from search results or "Add the current key"). Search finds a key by name, symbol, character
>   or a written shortcut (`ctrl+shift+t`); "Press a key" captures a key or shortcut from the
>   computer keyboard; "Hold with" chips add Ctrl/Shift/Alt(Option)/GUI(Command) to any key.
>   Shifted symbols and shortcuts need the 2026-12-26 firmware (notes/18, KBD high byte).
> - Gyro aiming: the activation / button / space selects are wired (they did nothing before).
> - Sticks & triggers: hair-trigger L/R (kept in EEPROM), snapback filter and Bluetooth start at
>   power-on (both reset at power-off); values are read from the controller on connect.
> - Headless check: `uv run probes/wb_uitest.py <dir>` (Playwright with system Chrome; checks key
>   binds, search, custom keys, capture, encode 892 B with no warnings, no console errors).

## 1. Vision & Design Philosophy

The G7 Pro browser workbench is a **zero-install Chrome/Edge web application** that scales seamlessly from a **V1 real-time hardware diagnostic & input tester** (buttons, Hall-effect sticks, Hall triggers, 6-DOF IMU, and unified Bluetooth/USB HID reports) to a **V2 full-featured hardware configurator** (response curves, deadzones, gyro mouse/ratcheting, cross-domain remapping across Gamepad/Keyboard/Mouse/Media, and multi-lane timed macros).

### Benchmark Synthesis

| Reference Project | Key Takeaway Adopted | Pitfall Avoided |
|---|---|---|
| **Wootility v5** (Wooting) | Gold-standard WebHID UX; bottom profile/layer bar; tactile visual sliders that preview live on hardware. | Over-reliance on full-screen modal overlays. |
| **Input Labs Ctrl** (`ctrl.inputlabs.io`) | Clean dark engineering aesthetic; world-class 6-DOF gyro tuning (ratchet clutch, deadband, acceleration) and multi-modal button slots. | Text-heavy parameter lists without live operating-point plots. |
| **c2cfg.html** (`third_party/c2-open-firmware/tools/c2cfg.html`) | Dual-transport resilience (`WebHID` + `WebSerial` debug log fallback); zero external runtime dependencies; live 240×240 canvas response plots. | Utilitarian form-table layout that lacks spatial controller mapping. |
| **DualSense Tester** (`ds.daidr.me`) & **Gamepadla** | Real-time stick XY circularity error (`%`) trace, raw report inspector, and polling jitter histograms. | Diagnostic-only view with no path to profile/macro editing. |

---

## 2. Structural Paradigm: Precision Engineering Workbench

Rather than burying settings behind nested popups or radial menus, the UI uses a **Precision Engineering Workbench** layout with a **Tactile Industrial** aesthetic (inspired by Teenage Engineering, Linear, and hardware oscilloscopes):

1. **Top Hardware Telemetry & Transport Bar (Persistent)**
   - **Device Identity**: `G7 PRO // LAB BENCH` + active firmware build tag (`BR23 CFW`) + CRC/slot badge.
   - **Transport Router Pills**: Independent connection indicators for **Pipe A (`WebHID`)**, **Pipe B (`WebSerial CDC`)**, and **Pipe C (`W3C Gamepad API`)**.
   - **Live Link Metrics**: Polling rate (`Hz`), frame-to-frame jitter (`ms`), and configuration state badge (`SYNCED` in green, `RAM PREVIEW` in amber, `GUARDED COMMIT` in orange).
2. **Left Domain Rail (V1 → V2 Scaling)**
   - **V1 // Diagnostics**: `01 TELEMETRY` (Input Matrix, Hall Stick XY & Circularity, 6-DOF IMU Oscilloscope, Unified HID Report Inspector).
   - **V2 // Tuning**: `02 STICK CURVES`, `03 6-DOF GYRO LAB`, `04 REMAP + MACRO SEQUENCER`, `05 CALIBRATION & EEPROM`.
3. **Central Bento Workspace**
   - 1px hairline module grid (`10px` gap) over a subtle `16px` dot-matrix background canvas.
   - Every tuning control is paired side-by-side with a **live telemetry plot** showing the real-time operating point dot moving along the transfer curve.
4. **Bottom Collapsible CDC Terminal & Staged Commit Drawer**
   - Streams live `WebSerial` CDC diagnostic lines (`bt`, `tstack`, `eewguard`, `hidtest`) on the left.
   - Houses explicit **`REVERT`** and **`WRITE TO DEVICE`** transaction actions on the right.

---

## 3. Visual Design System & Tokens

```css
:root {
  /* Tactile Industrial Dark Surfaces */
  --te-bg: #121316;          /* Main workbench canvas */
  --te-panel: #181a1f;       /* Bento module surface */
  --te-panel-hi: #1f2229;    /* Hover / active control surface */
  --te-well: #101215;        /* Oscilloscope & plot well background */
  --te-border: #2a2e37;      /* 1px structural hairline */
  --te-border-hi: #3c424f;   /* Emphasized frame border */

  /* Typography & Hierarchy */
  --te-text: #eceef2;        /* Primary readout text */
  --te-muted: #848b98;       /* Labels & secondary metadata */
  --te-dim: #525866;         /* Grid ticks & disabled states */

  /* Semantic Signal Accents */
  --te-orange: #ff5500;      /* Primary active input / Gamepad domain (RID 01) */
  --te-cyan: #00e5ff;        /* Live operating point / Keyboard domain (RID 02) */
  --te-green: #00e676;       /* Link healthy / Guard PASS / Mouse domain (RID 09) */
  --te-amber: #ffb000;       /* Unsaved RAM preview / Deadzone gate / Clutch held */
  --te-purple: #b388ff;      /* System / Consumer Media domain (RID 03) */
  --te-red: #ff3b30;         /* Hard-locked memory region / Fault / WDT alert */

  /* Font Stacks */
  --mono: "JetBrains Mono", "SF Mono", ui-monospace, Menlo, monospace;
  --sans: "Inter", -apple-system, BlinkMacSystemFont, sans-serif;
}
```

- **Numeric Discipline**: All live sensor values, coordinates, angles, percentages, and hex dumps use `font-family: var(--mono)` and `font-variant-numeric: tabular-nums` so fast-changing 250–1000 Hz numbers never jitter horizontally.

---

## 4. V1 & V2 Module Specifications

### 4.1 V1 Telemetry & Input Matrix (`01 TELEMETRY`)
- **Interactive Controller Schematic (SVG)**: Vector schematic of the G7 Pro showing face buttons (`A/B/X/Y`), D-pad, bumpers (`LB/RB`), analog Hall triggers (`L2/R2` fill bars + percentage), stick caps (`LS/RS` translating dynamically with XY tilt), system buttons (`Home/View/Menu/Share`), and extra/rear buttons (`M1–M4`). Clicking any part highlights its binding or dispatches a test event.
- **Hall Stick XY Scopes & Circularity**: Dual 2D vector scopes with inner deadzone ring (amber), outer threshold ring, persistent outer boundary trace, and live circularity error calculation (`CIRC ERR %`).
- **6-DOF IMU Oscilloscope**: Rolling 3-channel waveform (`Pitch`, `Yaw`, `Roll` in `°/s`) with peak/RMS noise floor readout.
- **Unified 243-Byte HID Report Inspector**: Live hex decoder segmented by Report ID (`RID 01` Gamepad, `RID 02` Keyboard, `RID 03` Consumer Media, `RID 09` Mouse) with changed bytes highlighted in `#ff5500` and one-click `hidtest 1|2|3|9` dispatch buttons.

### 4.2 V2 Stick Response Curves & Deadzones (`02 STICK CURVES`)
- **Interactive Transfer Function Canvas**: Plots physical stick deflection ($X \in [0, 1]$) against output value ($Y \in [0, 1]$) with shaded amber bands for inner axial/radial deadzone and outer saturation threshold.
- **Live Operating Point Dot**: A cyan dot (`#00e5ff`) rides along the orange transfer curve in real time as the user moves the physical stick, providing immediate tactile confirmation of micro-aim sensitivity vs. turn acceleration.

### 4.3 V2 6-DOF Gyro Lab (`03 GYRO LAB`)
- **Sensor Space & Target Matrix**: Segmented selector for output mode (`MOUSE 16-BIT [RID 09]`, `R-STICK EMULATION`, `FLICK STICK + GYRO`) and coordinate space (`WORLD-SPACE YAW + ROLL` vs. `LOCAL PITCH + YAW`).
- **Ratchet / Clutch Controls**: Defines how the user pauses gyro to reposition their hands (`ALWAYS ON + HOLD M1 TO SUPPRESS`, `ADS ONLY [L2 > 30%]`, or `CHORD TOGGLE`), paired with a live `STREAM: ENGAGED / SUPPRESSED` indicator.
- **2D Artificial Horizon + Mouse Delta Vector**: Tilts with controller Roll/Pitch while projecting the resulting `[dx, dy]` pixel vector from center; holding the clutch button visibly zeroes the output vector while the horizon continues to move.
- **Velocity Acceleration & Stillness Gate**: Dual-slope sensitivity curve (`Base RWS` → `Fast Accel Ceiling`) with a shaded stillness deadband (`°/s`) and a one-click **`ZERO GYRO BIAS (3s)`** calibration action.

### 4.4 V2 Layer Stack & Multi-Lane Macro Sequencer (`04 REMAP + MACRO`)
- **Layer Switcher Bar**: Top pills for `LAYER 0 // BASE`, `LAYER 1 // HOLD M4 (FN)`, and `LAYER 2 // ADS SHIFT`.
- **Multi-Modal Activator Slots**: Every physical button exposes 4 independent activator cards: `01 SHORT TAP`, `02 LONG HOLD (>180ms)`, `03 DOUBLE TAP (<140ms)`, and `04 CHORD`.
- **DAW-Style Multi-Lane Timeline**: Replaces fragile text-list macro editors with parallel horizontal tracks color-coded by HID report domain:
  - **Lane 1 (`KBD // RID 02`, Cyan)**: Key press/release blocks (`L-CTRL`, `SPACE`, etc.).
  - **Lane 2 (`PAD // RID 01`, Orange)**: Controller button/axis blocks (`L3 SPRINT`, `BTN_A`).
  - **Lane 3 (`MSE // RID 09`, Green)**: Mouse delta blocks (`DY +18px` recoil/camera compensation).
  - Includes a scrubbing playhead, `4ms` tick quantization, and explicit **Interrupt Policy** (`Release All on Abort` vs. `Complete Cycle`).

---

> Firmware status: §5 preview/commit, the §7 remap + shift layers, gyro (notes/19) and macros (M1-M8, blob v3, 2026-12-28) are implemented over CDC `cfg` (notes/18). Curves and WebHID transport are still pending. The Macro Studio edits name, mode, repeat length and steps (action text such as `KBD: E` / `MSE: DY +18`, start, length; 10 ms snap); recording turns key presses into steps from key down to key up.

## 5. Dual-Pipe Transport & Non-Destructive Memory UX

### 5.1 Three-Pipe Chrome Connection Router
The web app runs inside standard desktop Chrome/Edge with zero native drivers by combining three browser APIs into a single state store:

1. **Pipe A — `WebHID` (`navigator.hid`)**: Primary wireless/wired pipe. Connects to the G7 Pro (`VID 0x3537`, `PID 0x1022`) over **Bluetooth Classic** or USB. Receives all 4 unified input report IDs (`RID 1/2/3/9`) and exchanges binary/feature configuration frames.
2. **Pipe B — `WebSerial` (`navigator.serial`)**: Wired USB CDC diagnostic & command channel (`/dev/cu.usbmodemG7PRO*`). Streams boot/watchdog health (`rst_src`, `stable=1`, `btauto`, `eewguard`), executes interactive test commands (`bt`, `hidtest`, `tstack`), and triggers clean UBOOT entry (`boot`) without touching the rear pinhole.
3. **Pipe C — `W3C Gamepad API` (`navigator.getGamepads()`)**: Zero-permission instant fallback. Lights up basic button and stick telemetry the moment the user opens the page, before they even click a `WebHID` or `WebSerial` permission prompt.

### 5.2 Non-Destructive Staged Configuration & Guarded EEPROM UX
To uphold the workspace's hard safety invariants (never corrupting stock calibration/profiles or wearing non-volatile memory during slider drags), the UI enforces a strict **3-stage transaction model**:

1. **`SYNCED` (Green)**: UI matches the active configuration on the controller.
2. **`RAM PREVIEW` (Amber)**: Dragging any curve, deadzone, or gyro slider streams lightweight live updates into the controller's **working SRAM struct** (`0` flash/EEPROM writes). The user can test the feel in-game immediately; a power-cycle cleanly reverts to saved state.
3. **`GUARDED COMMIT` (Orange)**: Clicking **`WRITE TO DEVICE`** runs a pre-commit check:
   - Verifies that `eewguard` is `PASS` and target addresses lie strictly within the allowed custom region (`24C64 EEPROM 0x1F00–0x1FFF`: `g7_lkrec` pairing slots at `0x1F00–0x1F7F`, `g7_trigrec` trigger calibration + hair-trigger flags at `0x1F80–0x1F9F`, and `g7_stkrec` stick calibration at `0x1FA0–0x1FBF`, leaving stock `0x0000–0x1BFF` and flash `0xFC000+` untouched).
   - Computes and transmits a `CRC16-CCITT`, reads back the written page, and transitions back to `SYNCED` only on a byte-for-byte match.
   - Surfaces `btauto` status and watchdog recovery telemetry (`WDT 4.0s`) in the status drawer if a previous boot skipped BT autostart.

### 5.3 Firmware page (two-slot update over Pipe B)
Rail **Firmware** (`v-firmware`): shows both firmware copies (version, size, which one runs), takes the newest build (served as `/g7pro-slot.bin` by `scripts/g7-ui.sh`) or a chosen `g7pro-slot.bin`, checks the file before sending, writes it into the spare copy with progress and time left, and asks the user to hold **View + Menu 2 s** to install; then it reopens the port after the restart and shows the new running copy. Every failure says that nothing was installed. While it runs no other console line is sent. Protocol and code: notes/27, `tools/g7-workbench/g7ota.js`.

---

## 6. Headless Agent-Directed Operator Prompt HUD (`window.g7Bench.prompt`)

During firmware development, calibration, and hypothesis testing, an agent or test script often needs the human operator to perform a specific physical sequence on the controller (for example: *"rotate the sticks twice then A and then B"*, or the multi-stage `M+View+Menu` / `trig cal` procedure).

### 6.1 Design Principle: Zero UI Clutter Until Requested
- **Hidden by default**: No permanent wizard chrome or "Create Prompt" UI clutter is shown in normal operation.
- **Appears on demand**: When invoked programmatically, a high-contrast **Directed Input HUD Banner** slides open at the top of the workbench with a sequential step strip (`01`, `02`, `03`...) and live progress bars (`0.0/2.0 rev`, `0/3×`, `WAIT` → `✓ OK`), while the target controls on the SVG schematic and XY scopes pulse in cyan (`#00e5ff`).
- **Auto-verifies from live input**:
  - `rotate_sticks`: Tracks cumulative angular travel ($\sum |\Delta \theta| \ge N \cdot 2\pi$) while stick deflection magnitude is $\ge 55\%$.
  - `sweep_triggers`: Counts full-travel LT/RT cycles ($>235/255$ then released $<40/255$).
  - `press_button`: Detects rising-edge press of any of the 17 unified buttons (`A`, `B`, `X`, `Y`, `LB`, `RB`, `VIEW`, `MENU`, `LS`, `RS`, `HOME`, `SHARE`, `L4`, `R4`, `L5`, `R5`, `M`) or D-pad hat directions.
  - `neutral`: Verifies sticks and triggers remain at rest within deadband for $T\text{ ms}$.

### 6.2 Four Trigger Channels (Implemented in `tools/g7-workbench/index.html`)
1. **JavaScript / Browser Evaluation**:
   ```js
   window.g7Bench.prompt("rotate the sticks twice then A and then B");
   ```
2. **URL Query Parameter**:
   Open `tools/g7-workbench/index.html?prompt=rotate%20the%20sticks%20twice%20then%20A%20and%20then%20B`
3. **Automatic CDC Firmware Log Watcher**:
   When `WebSerial` is connected, incoming firmware lines (`trigcal: hands off...` and `trigcal: now press both triggers fully 3x and circle both...`) automatically launch and advance the corresponding visual prompt steps.
4. **Structured JSON Step Spec**:
   ```js
   window.g7Bench.prompt({
     title: "Custom Calibration Check",
     steps: [
       { type: "rotate_sticks", target: "BOTH", count: 2, label: "Rotate both sticks 2×" },
       { type: "press_button", button: "A", label: "Press [A]" },
       { type: "press_button", button: "B", label: "Press [B]" }
     ]
   });
   ```

---

## 7. Target Firmware Reprogramming Schema (`window.g7Bench.exportConfig()`)

The UI implements the full **GameSir Nexus–superset configuration target** (`03 REMAP+SHIFT`, `04 MACRO STUDIO`, `05 GYRO LAB`, `06 STICK+TRIG`) so firmware backend support can be wired against a concrete, self-contained schema:

1. **4 On-Device Profiles (`P1`–`P4`) × 5 Swap Sets (`L0` Base + `SHIFT 1`..`SHIFT 4`)**:
   - **Any Physical Input as Mode-Shift Key**: Each of the 4 Mode-Shift Swap Sets (`shifts[0..3]`) can bind **any** of the 24 physical inputs (`A`, `B`, `X`, `Y`, `LB`, `RB`, `LT`, `RT`, `L4`, `R4`, `L5`, `R5`, `LS`, `RS`, `DUP`, `DDN`, `DLT`, `DRT`, `VIEW`, `MENU`, `SHARE`, `HOME`, `M`, `STICK_DIR`) as its trigger, with independent `HOLD` (momentary layer shift) or `TOGGLE` (latching layer swap) behavior.
   -Clicking **`★ MAKE MODE-SHIFT KEY`** in the inspector immediately promotes the selected physical button to the active Swap Set's trigger key.
   - **4 Multi-Modal Activators per Input**: `tap` (normal press), `hold` (long press), `dbl` (double tap), and `toggle`, plus per-slot **Turbo** (`10–50 Hz`) and **Latch** flags.
   - **6 Cross-Domain Target Palettes**:
     - `PAD`: All 32 stock logical gamepad IDs (buttons + 8 stick direction accumulators `LS/RS UP/DOWN/LEFT/RIGHT`).
     - `KBD`: Full HID keyboard usage keys + modifiers (`RID 03`).
     - `MSE`: Mouse buttons 1–5, wheel up/down, cursor deltas, Sniper DPI scale, and Gyro Clutch (`RID 09`).
     - `SHIFT`: Direct assignment to `SHIFT: SET 1..4 (HOLD | TOGGLE)`.
     - `MACRO`: Trigger any of the 8 multi-lane macros (`M1`–`M8`).
     - `MEDIA`: Consumer media keys (`RID 02`) and system actions (`PROFILE CYCLE`, `HAIR TRIG TOGGLE`).
2. **Multi-Lane DAW Macro Studio (`04 MACRO STUDIO`)**:
   - Parallel tracks across `KBD (RID 03)`, `PAD (RID 01)`, and `MSE (RID 09)` with start offset (`ms`) and duration (`ms`) quantized to `4 ms` ticks, live keyboard/controller step recording (`● REC`), playhead scrubbing, and 4 execution policies (`ONCE`, `HOLD_LOOP`, `TOGGLE_LOOP`, `COMPLETE`).
3. **4-Mode 6-DOF Gyro Lab (`05 GYRO LAB`)**:
   - Supports **`MOUSE` (`16-bit RID 09`)**, **`RSTICK` (`Right Stick Camera` with Anti-Deadzone boost)**, **`LSTICK` (`Left Stick Steering`)**, and **`DPAD` (`4-Way Cardinal / 8-Way Hat Tilt` with engage angle° and hysteresis°)**.
   - Configurable activation (`ALWAYS_SUPPRESS` clutch, `ADS_LT`, `HOLD_ENABLE`, `TOGGLE`, or `SHIFT_LAYER` 1–4) and sensor coordinate space (`WORLD`, `LOCAL_YAW`, `LOCAL_ROLL`).
