---
name: g7-config
description: Change or look up the GameSir G7 Pro's button mappings, shift layers, turbo/latch, gyro settings and macros from plain requests ("in shift two, map L4 to Ctrl", "make holding R5 send F13", "make a macro that presses E twice and scrolls", "R4 should spam 1 while held", "what does M do?", "turn turbo on for A", "undo that"). Use whenever the user asks to remap, bind, unbind, add or move a shift layer, change gyro settings, create, change, bind or delete a macro, asks what a button or macro currently does on the controller, or wants the last config change undone. Works only through scripts/g7.sh config over the controller's USB cable.
---

# G7 Pro config: bindings, shift layers, gyro, macros

All reading and writing of the controller's settings goes through **`scripts/g7.sh config`**
(`tools/g7-config/g7-config.js`). Its output is the source of truth:

- names and the config format come from the workbench encoder (`tools/g7-workbench/g7cfg.js`),
  the same code the workbench writes with;
- what the controller will do comes from `impl/g7pro-fw/build/cfgsim`, the firmware's own
  parser, button engine and macro player (`src/core/g7_remap.c`) built for this computer;
- what the controller holds is read back over USB before and after every write;
- what the controller actually does comes from `try`: it presses an input inside the
  controller and records the engine's output, then compares that with the simulation.

Your job is only to turn the user's words into edits, run the tool, and show its output.

## Rules

1. **Facts come from the tool, not from memory.** In every session, run `vocab` and `show`
   before planning. Describe the controller's current state only from `show` output.
2. **Use only names `vocab` lists.** Map the user's words to them ("control" → `KBD: L-CTRL`,
   "command" → `KBD: CMD`, "left click" → `MSE: LEFT CLICK`) and say what you mapped. If two
   readings are plausible, ask.
3. **Nothing is written without a yes to the exact plan.** Show the plan output first.
4. **Stop on any `ERRORS`, `FAIL`, `MISMATCH` or `REJECTED` line.** Show it and explain it. Never work
   around it: don't edit the blob, don't send console commands, don't use the workbench instead.
5. **Talk to the controller only through this tool.** Never send CDC commands yourself
   (especially not `boot`, `reset` or `crash`).
6. **Macro timing comes from the firmware trace** in the plan ("played on the firmware's macro
   player"), not from your arithmetic. If the user asks what a macro does, quote that timeline.
7. Don't print the tool's state paths, console log or backups unless asked.

## Before you start

- The controller must be connected **by USB cable** and switched on.
- The **workbench must be disconnected**: click Disconnect, or close its tab. Only one program can
  use the controller's USB console. If the tool says another program is using it, ask the user to
  do that.
- If the tool says the controller stopped answering, pass on its unplug/replug instructions,
  one step per line.
- This works only where Claude Code runs on the computer the controller is plugged into.
  It doesn't work from claude.ai chat or from cloud sessions.

## Procedure

1. `scripts/g7.sh config vocab`: valid names, layers, slots, gyro fields, the edit format.
2. `scripts/g7.sh config show` (or `--profile N`). Note:
   - which profile it starts in;
   - each Shift layer's button;
   - the gyro button.
   The first line must say `Firmware check: OK`.
3. Resolve the request.
   - **Profile:** if not named, use the one `show` says the controller starts in, and say so.
   - **Layer:** the names are `Base` and `Shift 1`..`Shift 4`. "Layer two" is ambiguous: it
     could be Shift 2 or the second layer (Shift 1). Ask unless the user's wording settles it.
   - **Slot:** `tap` unless the user says hold, double tap or toggle.
   - **Side:** "Ctrl/Shift/Alt" mean the left key unless the user says right.
   - **Keys the game can't see:** World of Warcraft (retail, Classic, Forever) ignores F13-F24,
     and so do several other games. For WoW, suggest a modifier combo instead (e.g. `KBD: CTRL+ALT+F1`),
     but **never F4 with Ctrl or Alt**: Ctrl+Alt+F4 closed WoW (2026-12-28). The plan warns about
     combos that close or quit what has focus; never call a combo "unused" without that check.
     Checked 2026-12-28: F13 reached Windows (keycode 124) but WoW never bound it.
4. Write the edits as a JSON array to a file in the scratchpad (format below), then run
   `scripts/g7.sh config plan <file>`.
5. Read the result:
   - **ERRORS:** fix the edits if the cause is your mapping. Otherwise explain and ask.
   - **"nothing turns Shift N on":** the binding would never be used. Ask which button
     should turn that layer on, add a `shift` edit, and plan again.
6. Show the user the plan's **Changes**, **Simulated** and **Warnings** lines verbatim, in a code
   block. Then ask whether to apply it. Explain any warning in one plain sentence.
7. On yes, run `scripts/g7.sh config apply`, and report its first line verbatim. Mention that the
   previous config was kept and that "undo" goes back to it.
8. **Prove it on the controller** with `scripts/g7.sh config try --input <ID> --ms <N> --profile <P>`
   for each changed input:
   - **Tap:** `--ms 100`.
   - **Hold:** `--ms 400`, or longer than the hold binding's macro.
   - **Repeating macro:** at least two repeats, plus `--watch` long enough to see it stop.
   - **Shift layers, double taps and toggles:** `try` presses one input once, so it cannot reach
     these. Say that the simulation covers them.
   Show its timeline and its last line verbatim. `MATCH` means the controller did what the plan
   said. `DIFFERENT` means stop: show it, and suspect a button touched during the test first
   (ask, then try again once).
   - For about a second, the controller sends nothing to the computer or console it is
     connected to, and ignores real presses. Tell the user before running it.
   - It switches to profile P only for the test, then switches back. It never writes anything.
9. If the workbench is open, the user can reconnect it and load from the controller to see the
   change.

**What does it do?** For "what happens when I press X", `try` answers from the controller itself.
Use it alongside `show` when the user doubts the description.

**Undo:** `scripts/g7.sh config undo` plans a return to the config from before the last apply.
Show that plan, get a yes, then `apply`. `scripts/g7.sh config history` lists what was written.

## Edit format (one JSON array; `profile` is required, except in macro edits)

```json
[
  {"op": "bind",    "profile": 1, "layer": "Shift 2", "input": "L4", "slot": "tap", "action": "KBD: L-CTRL"},
  {"op": "unbind",  "profile": 1, "layer": "Base", "input": "A", "slot": "hold"},
  {"op": "inherit", "profile": 1, "layer": "Shift 2", "input": "L4"},
  {"op": "disable", "profile": 1, "layer": "Base", "input": "L5"},
  {"op": "flags",   "profile": 1, "layer": "Base", "input": "A", "turbo": true, "latch": false},
  {"op": "shift",   "profile": 1, "set": 2, "trigger": "M", "mode": "HOLD"},
  {"op": "gyro",    "profile": 1, "mode": "MOUSE", "act": "HOLD_ENABLE", "btn": "R4", "p1": 30},
  {"op": "default_profile", "profile": 2},
  {"op": "macro", "macro": 3, "name": "Loot", "mode": "HOLD_LOOP", "length": 0,
   "steps": [{"action": "KBD: E", "start": 0, "dur": 40}, {"action": "MSE: WHEEL UP", "start": 60, "dur": 20}]},
  {"op": "macro_clear", "macro": 3},
  {"op": "bind", "profile": 1, "layer": "Base", "input": "R5", "slot": "hold", "action": "MACRO: M3"}
]
```

- **`inherit`:** the input goes back to its Base bindings in that Shift layer.
- **`disable`:** the input does nothing.
- **`shift` with `"trigger": "NONE"`:** removes the layer's button.
- **`macro`:** M1-M8 are shared by all profiles. `name`, `mode`, `length` and `steps` are each
  optional; `steps` replaces all of the macro's steps. A macro does nothing until it is bound
  (`bind` with `"MACRO: M3"`), and binding an empty macro is an error, so define it first, in the
  same edits file.

### Macros

- **Steps:** each is `{"action", "start", "dur"}` in ms from the macro's start. The action is a
  `KBD:`, `PAD:`, `MSE:` or `MEDIA:` name from `vocab`, or a mouse move `"MSE: DX +18"` /
  `"MSE: DY -12"` (counts spread over `dur`). Steps may overlap: hold `KBD: L-CTRL` 0-100 while
  `KBD: C` is 30-60 gives Ctrl+C.
- **Timing:** the controller steps every 10 ms. Use 40 ms presses and 40 ms gaps unless the user
  gives times; never go under 20 ms for a key or button (the plan warns). "Press E twice" =
  `{"action":"KBD: E","start":0,"dur":40}`, `{"action":"KBD: E","start":80,"dur":40}`.
- **Mode** (ask if the user's words don't settle it):
  - `ONCE`: plays once, stops when the button is let go;
  - `COMPLETE`: plays once, always to the end (the safe choice for a short tap);
  - `HOLD_LOOP`: repeats while held ("spam", "while I hold");
  - `TOGGLE_LOOP`: press to start repeating, press again to stop ("auto-run", "toggle").
- **`length`:** for a repeating macro, the time from one start to the next. 0 means right after
  the last step, which leaves no gap. For "spam 1 every 100 ms" use `KBD: 1` 0-40 and
  `length` 100.
- **Slot:** a macro on `tap` starts when the button goes down. If the button also has a hold or
  double-tap binding, the tap becomes a 40 ms pulse on release, so `ONCE` would cut the macro
  off: use `COMPLETE` (the plan warns).
- **Reading the plan:** it lists each changed macro's timeline as the firmware plays it, then
  checks. Show the timeline too, and call out any line that doesn't match what the user asked.

### Examples

| User says | Edits |
|---|---|
| "in shift two, map L4 to control" (Shift 2 has a button) | `bind` profile P, `Shift 2`, `L4`, `tap`, `KBD: L-CTRL` |
| same, but `show` says Shift 2 has no button | ask which button; add `{"op":"shift","profile":P,"set":2,"trigger":"<it>","mode":"HOLD"}` before the bind |
| "holding R5 should send F13" | `bind` profile P, `Base`, `R5`, `hold`, `KBD: F13` |
| "make the M button do nothing" | `disable` profile P, `Base`, `M` |
| "put L4 back to normal in shift 1" | `inherit` profile P, `Shift 1`, `L4` |
| "gyro a bit faster" | read p1 from `show`, `gyro` with p1 raised a little (stay inside the slider range `vocab` gives), confirm the number with the user |
| "make R4 spam 1 while I hold it" | `macro` Mn (the first empty one in `show`), `HOLD_LOOP`, one step `KBD: 1` start 0 dur 40, `length` 100; then `bind` profile P, `Base`, `R4`, `tap`, `MACRO: Mn` |
| "tapping L5 should press E twice then scroll down" | `macro` Mn, `COMPLETE`, steps `KBD: E` start 0 dur 40, `KBD: E` start 80 dur 40, `MSE: WHEEL DOWN` start 160 dur 20; then `bind` `L5` `tap` |
| "delete macro 3" | `macro_clear` 3 (the plan warns if it is still bound; offer to `unbind` those too) |

## How the firmware behaves

The tool warns about each of these when it applies:

- **Layer fallback.** In a Shift layer, an input with no binding there uses its Base bindings. An
  input with any binding there uses only that layer's bindings.
- **Shift buttons.** A shift button does nothing else, with two exceptions:
  - bound (tap) in its **own** Shift layer, it sends that for as long as it is held, e.g. L4 =
    Shift 2 holding Ctrl+Alt (`bind` Shift 2, L4, tap, `KBD: L-CTRL+L-ALT`), so an add-on sees
    the modifiers before the next button;
  - bound in **another** Shift layer, pressed while that layer is on, it does that binding
    instead (hold R4 = Shift 1, then L4 = left click).
  Its Base bindings are ignored (the plan errors).
- **Highest layer wins.** If several Shift layers are on, the highest number wins.
- **Tap timing.** With a hold or double-tap binding, a tap is sent on release, as a short press.
- **Toggle on every press.** A toggle binding switches on or off with every press of that input.
- **Triggers.** Remapping LT/RT makes them on/off buttons, with no gradual value.
- **Macros.** A macro plays while its binding is active (ONCE / HOLD_LOOP) or to its end
  (COMPLETE); TOGGLE_LOOP flips on each activation. A new activation restarts ONCE / HOLD_LOOP.
  Everything a macro sends stops the moment it stops. Mouse moves add up exactly.

## Where things are

- **Tool, tests and simulator:** `tools/g7-config/g7-config.js`, `tools/g7-config/test.js`,
  `impl/g7pro-fw/tools/cfgsim.c`.
- **Test command:** `make -C impl/g7pro-fw cfgtool-test`. It also runs in `scripts/g7.sh test`
  when node is installed.
- **State:** `~/.local/state/g7-config/`:
  - `plan.json`: the pending plan;
  - `history/`: a backup before every write, plus `log.txt`;
  - `console.log`: config console lines only.
- **If `g7_remap.c`/`g7_remap.h` or `g7cfg.js` change,** run the tests. A failure means the tool
  and the firmware disagree: fix the encoder or the tool, never the check.
- **Background:** blob format in `include/g7_remap.h`; workbench config in notes/18.
