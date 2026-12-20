# OpenSir cross-check (`idiazraz/opensir`)

Inspected 2026-12-19 for relevance to the G7 Pro clean-room firmware work.

## Provenance / scope

- Repository: <https://github.com/idiazraz/opensir>, inspected commit
  `c8218de1ba5cfc28fc03ec538053d057f748149a` (2026-12-18), license MIT.
- Publicly credits the `xsyetopz/gamesir-fw` project (Unlicense) for the
  JieLi AC695X upgrade/`.ufw` protocol (`crates/opensir-core/src/{jieli,ufw}.rs`).
- Host-side Rust/Tauri tool only: USB scanner, firmware flasher, `.ufw`
  inspector/re-keyer, dock-RGB patch manifests, rescue planner. It contains no
  controller firmware, no SoC/BR23 bring-up, no input/trigger/IMU decode, and no
  emulator work. Its settings protocol is capture-based from a **6.38 (ZZZ)**
  G7 Pro in Xbox GIP mode (interface `ff/47/d0`, vendor command `0x0F`).
- Our target stays controller **v2.55** (`JS_3103_DV`). OpenSir is useful as an
  independent host-side oracle for profile bytes and flash-safety boundaries,
  not as an implementation source for the firmware rewrite.

## Profile layout cross-check (v2.55 disassembly vs OpenSir host capture)

OpenSir source: `docs/protocol.md`, `crates/opensir-core/src/config.rs`.
Our source: notes/07 §4.12.2 and the new helpers in
`impl/g7pro-fw/{include,src/core}/g7_action.{h,c}` (`g7_profile_*`).

| Item | OpenSir (6.38 ZZZ capture) | Stock v2.55 (disassembly) | Verdict |
|---|---|---|---|
| Profiles | 1..5, `0x1E0` bytes each | Five `0x1e0`-byte RAM structs at `0x16710`… stride `0x1e0` (table `0x1e26fb0`) | **Match** |
| Vibration | `0x20..0x23`, level × 25 (0..4), default `0x64` max | `0x1e0a9a8` sets `+0x20..+0x23 = 75` (level 3) | **Match** |
| Report rate | `0x30`: 1 = 500 Hz, 2 = 1000 Hz, 0 = 250 Hz inferred | `+0x30 = 1` default; codes confirmed by host capture | **Match** (250 Hz still inferred) |
| Stick blocks | `0x13C` / `0x15C`, byte +3 = inner deadzone | `0x1e0aaf4` sets axis descriptors `+0x13c` / `+0x15c`, `[3] = 10` | **Match** (default deadzone 10) |
| Button map | `0x40 + 7*(button-1)`; +2 type (`0` default, `1` button), +3 target | 20 × 7-byte slots at `0x40..0xcb`; `P[2]` remap enable, `P[3..5]` three action bytes | **Match for buttons 1..17 only** (see below) |
| A (button 9) remap | entry `0x78`; captured write offset `0x7a`, bytes `{1, 10}` for A→B | slot 8 base `0x78`; remap at `0x7a`, action0 at `0x7b` = target ID10 | **Exact match** (reproduced in `test_action`) |
| Triggers | guessed "probably `0x19D`, `0x1BE`" | Actual trigger descriptors at `0xCC` / `0xE8` (2 × `0x1C`); `0x19C` / `0x1BE` are action descriptors | **OpenSir wrong** |
| Button IDs 1..32 | Full 32-entry Nexus table | Stock action codes 1..32 (`0x1e1a4c0`): 1..4 d-pad, 5/6 L1/R1, 7/8 L3/R3, 9..12 Cross/Circle/Square/Triangle, 13 Home, 14 Share/View, 15 Options/Menu, 16 extra, 19/20 triggers, 21..28 axis directions, 29/30 plain stores, 31/32 extra | **Numbering matches**; 21..28 axis semantics match OpenSir's stick directions |
| Persistence | GIP `0x0F` read/write/commit implies host-readable profile storage | v2.55 profiles are runtime-initialized defaults; no default-profile blob found in 1 MiB backup | **Open question** (6.38-only or unseen path) |

### Concrete bug found in OpenSir's `config.rs`

`map_entry(button) = 0x40 + 7*(button-1)` is only valid where button ID equals
slot+1. Stock v2.55 maps the 20 slots non-linearly for the extra slots
(§4.12.2, verified in `0x1e0aaaa` and the descriptor walker):

| slot `k` | byte offset `0x40+7k` | stock ID | OpenSir `map_entry()` for that ID |
|---:|---:|---:|---:|
| 16 | `0xB0` | 17 | `0xB0` ✓ |
| 17 | `0xB7` | 31 | `0x112` (button 31) ✗ |
| 18 | `0xBE` | 18 | `0xB7` (button 18) ✗ (hits ID31) |
| 19 | `0xC5` | 32 | `0x119` (button 32) ✗ |

The same function also mislabels `0x19C` / `0x1BE` as probable trigger blocks;
those are the action descriptors (`0x1e0ab40`), while triggers live at
`0xCC` / `0xE8` (`0x1e0aa42`). OpenSir's tests only cover A = button 9, so the
error in the extra button range is untested there.

### Button naming notes

- OpenSir's 1..13 and 17..32 numbering agrees with stock function: 19/20 are
  virtual trigger fields (key1 bits 12/13 + end-stops 29/30), 21..28 are the
  left/right stick direction accumulators in `0x1e1a4c0`, 29/30 are plain
  store outputs (OpenSir names them touchpads; G7 Pro has none), and
  17/18/31/32 are the four extra remappable slots (OpenSir labels L4/R4/L5/R5;
  stock has no such strings — physical labels of PC0/PB9/PR1/PC7 remain open).
- ID 14/15 align with Xbox View/Menu (stock logs "Share"/"Options" on key1
  bits 19/20). ID 16's physical label remains open: OpenSir calls it "Share",
  while stock's "power on Share press" log fires on bit 19 (ID14).

### Targets above 32

OpenSir notes that Nexus keyboard/mouse/macro/shift target numbers "follow
after 32" but are unmapped. Our stock action-byte decoder (`g7_action_decode`,
from `0x1e1aaca` tables) already covers the device side: 1..32 logical,
50..148 keyboard usages/mods, 149..155 consumer, 200..204 mouse buttons,
205/206 wheel, 230/231 misc. A 7-byte slot stores three action bytes
(`P[3..5]`), so OpenSir's single target byte is just the first action slot in
the simple button-remap case. Mapping a host-UI target number above 32 to a
stock action byte is still open; the 50..231 device codes are what our
firmware consumes.

### Profile persistence

OpenSir reads and writes profiles over GIP `0x0F` (`03` write, `04` read,
`21` commit; replies via `0x10` stream) on 6.38 ZZZ. On our v2.55 backup there
is no default-profile blob: scanning the full 1 MiB image for the stock pattern
(`+0x20..23 = 4b 4b 4b 4b`, `+0x30 = 1`, `+0x41 = 0x0a`) yields zero hits,
VM uses 101 B, BTIF 15 B, key_mac is empty, the slot-B tail gap is erased, and
`cfg_tool.bin` is only 897 B of non-profile data. Whether v2.55 GIP writes are
runtime-only, or 6.38 added persistence, is logged in `HYPOTHESES.csv`.

## Reuse plan and attribution (deferred until needed)

No OpenSir code has been copied into this repo; the new `g7_profile_*` helpers
are clean-room from stock v2.55 disassembly, with OpenSir used only as a
cross-check. If we later want a custom `.ufw` builder or a host rescue tool,
the MIT-licensed `crates/opensir-core/src/{ufw,jieli,rescue}.rs` contain
container parsing/re-keying, the GIP `JSUD` upgrade protocol, and a bank-aware
write guard whose protected-tail boundary (`0xFC000..`) and dual-bank layout
match our `g7_store.h`. Attribution required: MIT notice for `idiazraz/opensir`
plus its credit to `xsyetopz/gamesir-fw` (Unlicense). Its raw-`sg` rescue
implementation is Linux-only and less convenient than our `jl-uboot-tool`
UBOOT path, so borrow logic only where it adds value.

## Verification

- `test_action`: 421 checks, 0 failed (adds profile layout/defaults/remap
  checks including OpenSir's captured A→B write).
- `src/core/g7_action.c` cross-compiles with `pi32v2-clang`.
