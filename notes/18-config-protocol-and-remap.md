# 18 — Workbench config: protocol, blob, remap engine

Phase 1 of the notes/12 spec: §7 remap + shift layers, plus the §5 SYNCED → RAM PREVIEW →
GUARDED COMMIT model. Live-verified 2026-12-22, over BT to the Mac and through the Chrome
workbench (CDC).

## Pieces

| piece | file |
|---|---|
| blob format, validator, compiler, engine (host-tested, `tests/test_remap.c`, 202 checks) | `include/g7_remap.h`, `src/core/g7_remap.c` |
| EEPROM area map + write guard | `include/g7_eemap.h`, `src/core/g7_eemap.c`; used by `g7_eeprom_write_page` |
| target: staging, preview, commit, boot load, `cfg` console command | `src/target/g7_cfg_target.c` |
| JS encoder (UI `exportConfig` store → blob → `cfg` lines) | `tools/g7-workbench/g7cfg.js` |
| UI glue (badge, preview debounce, WRITE TO DEVICE, REVERT, sync on connect) | `tools/g7-workbench/index.html` (`pushConfig`, `syncCfgStatus`) |
| CLI push | `probes/g7_cfg_push.py <blob> [--apply\|--commit]` |

## Storage

The blob is up to 3328 B, stored at blob offset `off`:
- `off` < 2560 → EEPROM 0x0C00+off
- otherwise → 0x1C00+(off−2560)

Both areas were 0xFF in the stock backup. The user approved them on 2026-12-22. The guard
allows writes of 1–32 bytes that stay inside one page and one area. `eewguard` checks that
0x1840, 0x0BE0, 0x1600, 0x1BE0 and 0x1FF0+32 are all refused (PASS live).

Blob v1 layout: see the header comment in `g7_remap.h`. It is a 12-byte header ('GC', ver,
nprof, len, CRC16-CCITT over [8,len), default profile), followed by per profile: shift
triggers/modes and 6-byte entries {layer, input, act|turbo<<4|latch<<5, kind, code}.

## Console protocol (CDC, one command per line, ≤ 111 chars)

| command | reply |
|---|---|
| `cfg` | `cfg: src=none\|eeprom\|ram len= crc= prof=a/n layer= stage= busy= unsup=` |
| `cfg begin <n>` | `cfg: begin n` (n ≤ 3328) |
| `cfg w <off> <hex>` (≤ 48 B; the UI sends 48 B lines) | `cfg: ok off` |
| `cfg end` | `cfg: staged len= crc= rc=` (rc = profile count, or negative error) |
| `cfg apply [p]` | `cfg: preview queued` → `cfg: preview len=.. (not saved)` |
| `cfg commit [p]` | `cfg: commit ok len= crc= pages= written=` (1 page per app_core tick, unchanged pages skipped, full read-back; about 0.6 s for 27 pages) + 3 white LED blinks |
| `cfg revert` | reloads EEPROM (or identity) |
| `cfg clear` | erases the 12-byte header → no stored config, legacy engine |
| `cfg profile <p>` | switch active profile (RAM) |
| `cfg read <off>` | 4 × `cfg: r off hex` (32 B), `cfg: r end len` |
| `cfg press <in> <ms> [watch]` | `cfg: t start press …`, `cfg: o <t> b= m= k= mb= c= x= y= w= l=` per output or layer change, `cfg: t end <t>` (output kept off the host; 2026-12-28, see Macros) |
| `cfg watch <ms>` | the same log for real presses (sent as usual) |

All EEPROM writes run in app_core (`g7_cfg_tick`). Console commands only set request flags.

## Engine semantics (`g7_remap_tick`)

- **No config:** `g7_cfg_tick` returns 0 and the legacy engine runs. Output is unchanged from
  before.
- **Layers:**
  - Layer = highest active shift set, from HOLD/TOGGLE trigger keys or SHIFT bindings.
  - The layer is captured at press, so releasing the shift key first doesn't change a held key.
  - Layers 1–4 inherit the L0 cell when they have no entries.
  - An L0 input without a tap entry is disabled.
  - Shift trigger keys output nothing themselves.
- **Activators:**
  - tap = released < 180 ms.
  - hold = > 180 ms.
  - dbl = second press within 140 ms. A tap waits 140 ms only when a dbl binding exists.
  - toggle = flips on each press.
  - A resolved tap is pulsed for 40 ms.
- **Cell flags:** turbo makes the cell's output 20 Hz while held; latch makes an activation
  toggle a latched state.
- **Triggers:** analog only while the effective cell is the plain identity; otherwise digital
  0/255.
- **Targets:**
  - PAD: buttons and stick directions.
  - KBD: code low byte = HID usage (≤ 0xE7; 0xE0–0xE7 are the modifiers themselves), code high
    byte = modifier mask held with the key (bit 0 LCtrl, 1 LShift, 2 LAlt, 3 LGUI, 4–7 the right
    ones). So `!` = 0x021E (Shift+1), Ctrl+Shift+T = 0x0317, Cmd+Space = 0x082C. `kind_ok`
    rejects a low byte > 0xE7; `add_key` ORs the high byte into the report's modifier byte.
    Added 2026-12-26 (host test `test_kbd_modifier_combo`; live: a 46 B blob with `!` and
    Ctrl+Shift+T gave `cfg: preview len=46 … (not saved)`, firmware slot sha256 `a0c3e2b9…7f43`).
    Older firmware rejects these codes with `cfg: preview rejected`.
    The controller types as a US-layout keyboard: characters with no US key (€, é) can't be bound.
  - MSE: buttons, wheel (1 notch per press), cursor (8 counts per tick).
  - MEDIA: consumer usages.
  - SYS: profile cycle (ring shows 1–4 quarters), hair-trigger toggle.
- **Not played yet** (counted in `unsup`): MACRO, MSE sniper/gyro codes, and the UI's STICK_DIR
  inputs (the encoder skips them).
- **M key:** raw key1 bit 22. It's debounced into the engine input as `G7_BTN_M` and isn't part
  of the legacy HID buttons.

## Live results 2026-12-22

- `default.bin` (850 B, CRC b8d8) via `g7_cfg_push.py --apply`:
  - A alone outputs nothing.
  - L4+A types spaces; L4+X types "r".
  - M+A cycles the profile; the ring shows 2, then 3 quarters. Before the M-key fix, M was
    missing from the engine input.
- Commit: `pages=27 written=27`. After a soft reset: `cfg: boot: eeprom len=850 crc=b8d8 prof=1/4`.
- Workbench in Chrome:
  - Connect shows DEVICE DIFFERS.
  - Editing A → KBD E gives RAM PREVIEW, and A types e.
  - WRITE TO DEVICE gives SYNCED.
  - Device now `src=eeprom len=844 crc=67ab`.
- EEPROM re-dump vs backup: 946 bytes differ, 0x0C00–0x1FBF, **none outside** the allowed areas.

## Next phases (spec order)

1. 06 curves and dead zones
2. 04 macros (multi-lane playback)
3. 05 gyro (IMU driver)
4. Read-back of the device blob into the UI (`cfg read` + decoder)
5. Persist the active profile
6. Config over BT HID feature reports (WebHID)
7. Telemetry

## Workbench loads the controller's config on connect (2026-12-23)
- Problem: the workbench always started from built-in defaults (gyro OFF, demo swap sets).
  It keeps nothing across reloads, and every change sends the WHOLE blob. A reload
  followed by any slider move would overwrite the controller's saved setup with those
  defaults. It also showed gyro OFF while the controller was in MOUSE mode.
- Fix: on Serial/CDC connect, the workbench runs `cfg`, then reads the live blob with
  `cfg read <off>` (4 lines of 32 bytes each). `G7Cfg.decode()` + `G7Cfg.mergeInto()`
  (tools/g7-workbench/g7cfg.js) load it into configStore. Re-encoding is then compared
  byte-for-byte; a node round-trip test of an encoded store came back identical.
  `pushConfig` (and so every slider, Save, and the track-page bridge) refuses to send
  until that load has succeeded. Edits made before connecting are dropped and logged.
- Encoder `GSPACE` gained `PLAYER: 3`, so a stored player-space blob round-trips.
- 2026-12-23: the blob saved in EEPROM was still **v1** (844 B, CRC 67ab), which has no gyro
  block. That means gyro OFF after every reset; all gyro mouse use so far had been a RAM
  preview, lost on the pin reset. Fixed by loading the v1 blob, adding P1 gyro MOUSE p1=28
  (other values at defaults), and running `cfg commit`. Result: v2, 892 B, CRC 7ab4,
  `commit ok … read-back` (28 pages, 23 written).
- The workbench WebSerial picker is now filtered to the controller's log CDC 3537:01AB. The
  receiver's CDC (3537:01AC) appears in the picker too, and picking it made every `cfg`
  command time out (the receiver answers `cmd: unknown`).

## Console jam (CDC silent until a USB replug), 2026-12-23/24

Symptom, 4 times, always during or right after a workbench (Chrome) session: the controller's CDC
console sends nothing and runs no commands; gyro/BT/HID keep working; a USB-C replug (bus reset,
MCU keeps running) brings it back. Not the cable (one cable was damaged on 2026-12-24, but jams
happened the night before too) and not the workbench (a Python probe gets no reply either).

Evidence (2026-12-24):
- During the jam the controller **read nothing**: after the replug, the first `cfg` came back as
  `cfg: ok 480`, i.e. it completed a half-received `cfg w 480 …` line still sitting in the
  console's command buffer since the jam began (a 75-byte `cfg w` line is two USB packets; the
  second was never read). So both directions stop: either the log task stopped looping or
  `g7_cdc_port_open()` went false (only `cdc_reset`, a bus reset, clears its bits).
- The SDK bulk read inlined in `g7_log_flush` is bounded (2-tick jiffies limit, 20000-iteration
  register waits), so one read cannot hang forever.
- Not reproduced from Python (`jamrepro.py`/`pushloop.py` in the scratchpad): closing mid
  `imu mon` stream, never reading while it streams, `cfg read` bursts, 30 full config pushes
  with `imu mon` on, all fine.

Instrumentation (flashed 2026-12-24, `g7_log_watch()` from app_core every 16 loops, RAM only):
- jam kind 1 = log task loop counter unchanged for 1.5 s (saved stack words captured, symbolize
  against `build/g7pro.elf`); kind 2 = host has DTR up, lines wait, no CDC write for 1.5 s.
- the record is logged as `usbjam:` lines once output flows again (e.g. after the replug);
  CDC `usbdiag` prints live state (`state` = bmTransceiver, `ctl` = SET_CONTROL_LINE_STATE count
  / last wValue, `resets` = bus resets, ages of last loop/write/read, IN/OUT CSRs) and the last
  record. emu-test asserts no jam is recorded during the emulated boot.
- Workbench: sends `usbdiag` on connect (file log `$TMPDIR/opencode/g7-wb-YYYYMMDD.log` has
  every CDC line in/out) and tells the user to replug on a reply timeout.

Next jam: replug, read the `usbjam:` lines from the workbench file log or `usbdiag`. Kind 1 with a
stack → find the blocking call. No record (kind 0) but silence → the port-open bits were cleared
(bus reset seen in `resets`, no later SET_CONTROL_LINE_STATE in `ctl`).

### Update 2026-12-24 (afternoon): it is a RECEIVE-side jam

Jam #5 hit while the user tuned in the workbench (`cfg w 144 …`, a ~110-byte line = two USB packets).
The workbench file log shows the controller **kept sending** (gyro lines) for 28 s afterwards while
two later `cfg begin 892` got no reply: only host→device stopped. Earlier "silent" jams fit too:
with no command read, `imu mon` never started, so nothing was sent. Both jams with a known line
(#4 `cfg w 480`, #5 `cfg w 144`) stopped after the first 64-byte packet of a two-packet line.
The SDK read in our image ping-pongs the OUT DMA address in software per packet (ROM `rom.lst`
version is the simple RxPktRdy → RXCOUNT → copy → FlushFIFO one); a back-to-back second packet
is the suspected race. Not reproduced on an idle controller: 60 pushes × 19 two-packet lines with
`imu mon` on were clean (the user's sessions also had BT HID traffic, buttons and gyro motion).

Changes:
- Workbench (`g7cfg.js` `toLines`): 24-byte chunks, every console line ≤ 61 bytes = one packet.
- Firmware: jam kind 3. Once a second, if nothing was read for 1.5 s but the OUT CSR shows
  RxPktRdy, and that persists 1.5 s, record (`usbjam: rxcount= rxcsr= rx irqs= reads=`) and
  release the packet (`g7_usb_rx_release`, the SDK's own FlushFIFO write). `usbdiag` shows
  `rx irqs/reads/heals/rxcount`. If a jam recurs with RxPktRdy clear, the record stays empty and
  `irqs` vs `reads` tells whether the host's packet ever raised an interrupt.

## Profile 1 reset to a plain gamepad (2026-12-26)

- The saved config still had test bindings on profile 1: A = keyboard `e`, gyro mouse always on,
  and L4/R4/M as shift keys with demo layers.
- Before the change, the 892 B blob was read with `cfg read` and kept at
  `probes/out/cfg-backup-20261226-892B.bin` (sha256 `500b62d6…7b99`).
  - It decodes and re-encodes byte-identically.
  - To restore it: `probes/g7_cfg_push.py probes/out/cfg-backup-20261226-892B.bin --commit`.
- Profile 1 now maps every base button to itself (`PAD: <id>`), with no shift triggers, no
  layers and gyro off. Profiles 2–4 are unchanged.
- Committed: `cfg: commit ok len=832 crc=d692 pages=26 written=25`, then
  `cfg: src=eeprom len=832 … prof=1/4 … unsup=0`.
- Same day, at the user's choice: gyro mouse **only while R4 (right back paddle) is held**.
  - Gyro block: mode MOUSE, act HOLD_ENABLE, btn R4. The other values are the old profile's
    (WORLD, p1=50, p2=20, p3=6, p4=75, p5=80, p6=15).
  - R4's base binding is `PAD: DISABLED`, so it sends nothing else. `btn_held()` reads the raw
    input, so the hold still works.
  - Committed: `cfg: commit ok len=832 crc=4001 pages=26 written=4`.
  - Full EEPROM re-dump (`probes/g7_eedump.py`): 1016 bytes differ from the backup, at
    0x0c00–0x0f7b, 0x1f00–0x1f3f and 0x1f80–0x1fbf, none outside the allowed areas.

## Config tool and skill: `scripts/g7.sh config` (2026-12-28)

Plain-language config changes ("in Shift 2, map L4 to Ctrl") are done by Claude Code through the
`g7-config` skill (`.claude/skills/g7-config/SKILL.md`, linked into `.opencode/skills/`). The
skill only turns words into edits. The tool `tools/g7-config/g7-config.js` (node) does all reading,
checking, writing and verifying. The workbench is unchanged, apart from `g7cfg.js` exporting its
name tables.

**Commands:** `vocab`, `show [--profile N] [--save FILE]`, `plan EDITS.json`, `apply`, `undo`,
`history`, `try` (added with macros, below). Edits are a JSON array of ops: `bind`, `unbind`, `inherit`,
`disable`, `flags`, `shift`, `gyro`, `default_profile`, `macro`, `macro_clear`.

**Where the truth comes from**
- **Names and format:** `tools/g7-workbench/g7cfg.js`, the workbench's own encoder. `vocab`
  prints its tables, and slot timings and the area size come from `g7_remap.h` / `g7_eemap.h`.
- **Firmware check:** `impl/g7pro-fw/tools/cfgsim.c` is built from `g7_remap.c` + `g7_lkrec.c`
  (`make -C impl/g7pro-fw cfgsim`).
  - Every new blob goes through `g7_cfg_validate`.
  - The `g7_cfg_compile` view of every profile must equal what the tool means, line by line.
- **Simulation:** every changed binding is played on `g7_remap_tick`. The simulator turns the
  layer on the way the firmware does (holds or presses its shift button), then taps, holds,
  double-taps or toggles the input. The output must contain the expected HID keys, buttons or
  usages.
- **Device:** before writing, the live blob is read and must equal the plan's base. After `cfg commit`,
  it is read back and must be byte-identical, with `src=eeprom`. A backup of the previous blob is kept
  in `~/.local/state/g7-config/history/`.

**Transport:** `/dev/cu.usbmodemG7PRO*` opened by node with `tty.ReadStream` and `setRawMode`. The
protocol is the same as the workbench's: 24-byte `cfg w` lines, each acknowledged, and `cfg commit`
waited for up to 20 s. Only `cfg` commands can be sent (the tool refuses anything else), and only
`cfg:` lines are logged. Device log lines can hold BT addresses, so they are not logged. The
workbench must be disconnected, since the port is exclusive.

**Live test 2026-12-28**
- Planned profile 4 (demo data, unused) · Base · R5 · hold = `KBD: F13`.
- Simulation: tap R5 → gamepad R5; hold 330 ms → F13.
- `apply`: 4001 → 08ad (838 B), read back identical.
- Applying the same plan again was refused (plan consumed).
- `undo` + `apply`: 08ad → 4001 (832 B). A saved copy compares byte-identical to the original.

**Engine behaviour found or confirmed with the simulator** (the tool warns about each):
- **Toggle on every press.** A cell's toggle binding flips on every press, including presses meant
  as a tap, hold or double tap.
- **Delayed tap.** With hold or dbl set, the tap is sent on release as a 40 ms pulse.
- **Shift buttons.** A shift button (`shift_trig`) consumes every other binding on it
  (`is_shift_key`).
- **Layer replacement.** A Shift-layer cell with any entry replaces the whole Base cell in that layer.

**Tests:** `make -C impl/g7pro-fw cfgtool-test` (575 checks at first, 639 with macros and `try`;
also part of `make test` when node is installed). They cover:
- every vocabulary action bound and played on the engine;
- golden HID values;
- layer, slot and review rules;
- edit validation;
- a firmware check that catches both a mismatch and an invalid kind (rc=-5).

**Prior art:** `probes/g7_cfg_push.py` pushes a whole saved blob. It is still the way to restore
the 2026-12-26 backup.

**Limits:**
- macOS only. Windows needs a serial transport, and `--port` is the hook for it.
- Controller stick-direction remaps (`STICK_DIR`) are not offered, same as the workbench.
- (Macros were refused until the same day: see the next section.)

## Macros M1-M8: blob v3, firmware player, tool, workbench (2026-12-28)

**Format (blob v3, `g7_remap.h`).** One macro section after the last profile:
- `u8 count` (0-8): macro i is M(i+1), the target of `G7_RK_MACRO` code i.
- Per macro: `u8 mode`, `u8 steps` (0-64), `u8 name length` (0-16), `u16 length ms`, the name
  (ASCII), then 8-byte steps: `u8 kind, u8 0, u16 code, u16 start ms, u16 dur ms`.
- Kinds: `PAD`/`KBD`/`MSE`/`MEDIA` with their binding codes, or `G7_MK_MOVE_X/Y` (0x10/0x11; the
  code is signed mouse counts).
- The cycle length is `max(length, end of the last step)`. `length` 0 means right after the last step.
- `g7_cfg_validate` walks it: error -7 for a bad mode, too many steps, a long name, a bad step or a
  short section. Versions 1 and 2 still load, with no macros.
- The workbench encoder writes v3 **only when a macro is used**, so existing configs stay
  byte-identical v2. The live 4001 blob is unchanged.
- The format allows more than the EEPROM area: 8 × 64 steps ≈ 4.3 KB against 3328 B. The encoder
  and the tool refuse a blob that does not fit.

**Player (`g7_remap.c` `macros_tick`, `macro_window`)**, run inside `g7_remap_tick` (10 ms tick):
- **Active.** A macro binding is "active" like any binding: a tap while held (or for the 40 ms
  pulse), a hold once decided, a toggle while on. `g7_remap_t.mac_level` collects these per tick.
- **Modes:**
  - `ONCE` plays while active and stops at its end or on release.
  - `HOLD_LOOP` repeats while active.
  - `TOGGLE_LOOP` starts or stops on each activation edge.
  - `COMPLETE` plays to the end and ignores new activations while it plays.
  - A new activation restarts `ONCE` and `HOLD_LOOP`.
- **Steps.** A tick outputs every step that is down at its time, plus every step that started
  since the last tick. So a 4 ms step still lasts one tick, and none is skipped.
- **Mouse moves.** A MOVE step adds its share of the ms slots since the last tick
  (`amt*(hi-st)/dur - amt*(lo-st)/dur`), so the per-tick shares add up to exactly the step's amount.
- **Wheel.** One click at the step's start.
- **Stopping.** Everything stops the tick the macro stops.
- **Empty macro.** Activating one counts in `unsup=`.
- **Profile changes.** `g7_cfg_target.c load_live` rebuilds the macro table
  (`g7_cfg_macros`, pointers into `g_live`) whenever the live blob or profile changes, and a
  profile load stops playing macros.
- **Host tests:** `test_remap` `test_v3_macros` covers every mode, the exact MOVE totals, a short
  step, the wheel, an empty macro, a hold slot, a profile reload, every -7 case, and v2 with a
  macro binding.

**Tool (`scripts/g7.sh config`).**
- **Ops:** `macro` (macro 1-8; name, mode, length and steps, each optional) and `macro_clear`.
  `bind` accepts `MACRO: Mn`.
- **Firmware check:** compares cfgsim's `dump` `M`/`S` lines too.
- **Simulation:** cfgsim's new `trace <ms>` prints each changed tick with exact mouse and wheel
  amounts, and cfgsim now ticks every 10 ms, like the firmware.
  - Every changed or newly bound macro is played once as `COMPLETE`. The checks: every step comes
    out at its tick, mouse totals are exact, wheel clicks match, and everything is released after
    the end.
  - Then the macro is played in its own mode: `ONCE` stops on release, `HOLD_LOOP` repeats and
    stops, `TOGGLE_LOOP` keeps playing and stops on the second press.
  - A binding that starts nothing is a FAIL, e.g. `ONCE` on a 30 ms tap whose first step comes later.
- **Warnings:**
  - two presses of the same output with no release between them;
  - a key step under 20 ms;
  - `ONCE` on a pulse tap;
  - `TOGGLE_LOOP` on a toggle slot;
  - an unbound macro;
  - a cleared macro that is still bound;
  - a loop that is never released between repeats;
  - a length shorter than the steps.
  Binding an empty macro is an error.

**Live test hooks (firmware, CDC, 2026-12-28).**
- **`cfg press <input> <ms> [watch]`** ORs the input into the real buttons for `ms`. For `watch`
  ms (default `ms+500`) it logs every change of the remap output or of the active layer:
  `cfg: o <t> b= m= k=a,b,c,d mb= c=x,y x= y= w= l=`, then `cfg: t end`.
  (Layer changes were added 2026-12-28: a shift button changes no output, so before that `try`
  on a shift button reported DIFFERENT although the controller was right.)
  - Output is zeroed during the window, so nothing reaches the host.
  - Real presses in that window are dropped too.
- **`cfg watch <ms>`** only logs, and real presses are sent as usual.
- Both need a stored or previewed config.
- **`g7-config try --input ID --ms N [--watch N] [--profile N]`** uses `cfg press`. It switches
  the profile only for the test, then switches back. It compares the controller's timeline with
  cfgsim's: the same presses, times within 20 ms, and exactly the same mouse and wheel totals.

**Live results 2026-12-28** (firmware with the macro player, then with the test hooks; both
flashed by dev-cycle, `READBACK VERIFY OK`; the CDC `boot` that started the second flash ran on the
first macro build):
- **Old config still loads.** The 4001 config (v2) loads unchanged: `cfg: boot: eeprom len=832
  crc=4001`.
- **Before any macro:** `try --input A --ms 200` → A down 0, up 210 ms → MATCH.
- **The macro test:**
  - Planned M1 "Loot" `HOLD_LOOP` with length 200: E 0-40, E 60-100, wheel up at 120,
    DY +18 over 100-156.
  - Bound to profile 4 · Base · R5 · hold.
  - Applied: 4001 → 1633 (880 B), read back identical.
  - `try --input R5 --ms 650 --profile 4`: the hold was decided at 189 ms. Two full plays
    followed (E 189-229, 249-299, 389-439, 449-489; wheel up at 319 and 509; mouse down 36 =
    2 × 18), then a third play cut at the release (E 589-637, 649-659). Everything stopped at
    once → MATCH with the simulation.
- **Restored:** `undo` + `apply` → 4001, read back identical. The controller holds the user's
  config again.

**Workbench.**
- **Macros page:** no longer developer-only or "Preview". The demo macros are gone: 8 empty
  slots, nothing sent until one is made.
- **Editor:** each step's action is a text field checked by the encoder (`G7Cfg.parseStep`). It
  also has name, mode and "Repeat every (ms)" fields, a 10 ms snap, and records key down → key
  up as steps.
- **Buttons → Macros chips** name M1-M8 from the store.
- **Loading from the controller** brings the macros in. `encode(merge(decode(b))) == b` holds for
  v3.

## Shift buttons with a second job (2026-12-28)

A shift button bound in another Shift layer acts as that binding when it is pressed while that
layer is already on (decided at the press, from last tick's layer; kept until it is released and
idle: `g7_remap_t.as_key`). Example: profile 1, R4 = Shift 1, L4 = Shift 2, Shift 1 binds L4 to
left click: hold R4, then L4 = left click; L4 alone = the F-key layer. Its Base and own-layer
bindings stay ignored (`g7-config` errors on them). Host test `test_shift_dual_role`.

Own layer (same day): a shift button bound (tap) in its own layer sends that binding while it is
held, with the layer (`own_layer()`, key layer forced to it). Use: L4 = Shift 2 holds Ctrl+Alt, so
the WoW add-on Pocket Bar sees the modifiers as soon as L4 is down; A then adds F1. Base bindings
on a shift button are still ignored.

