# Stock controller firmware v2.55 — RE map & workflow

Target: GameSir G7 Pro controller, stock firmware **JS_3103_DV v2.55**.
Image: `binaries/g7pro-official/extracted/controller-v255/dec/app.bin`
- sha256 `aaa9b8f29fc4025f426d6acd5d813d59da7c83d45a590eadf3ffeae9edda49c9`
- size 391,684 B (`0x5fa04`), XIP base/entry `0x01E000C0` (confirmed by `pi32fw base`)
- build date string `Nov 25 2026` at VA `0x1e27fa4` (file `0x27ee4`)

Status: first-pass static map (2026-12-19). **No code was executed on hardware
for this pass**; all findings are from static disassembly/strings/data. Confidence
labels below are explicit.

## Address conventions (important)

- **VA** (XIP address) = `0x1E000C0 + file_offset` for everything in `app.bin`.
  All addresses in this note are VAs unless marked `file off`.
- **Code regions** (`pi32fw map --base 0x1E000C0`):
  - `file 0x0 .. 0x25800` (VA `0x1e000c0..0x1e258c0`), code score 0.968
  - `file 0x32c00 .. 0x3d800` (VA `0x1e32cc0..0x1e3d8c0`), code score 0.956
  - `file 0x3dc00 .. 0x5d400` (VA `0x1e3dcc0..0x1e5d4c0`), code score 0.960
  - remaining areas are strings/data/zero; 31 regions total.
- **Boot-RAM block**: `app.bin` file offset `0x52004..0x5fa04`
  (VA `0x1e520c4..0x1e5fac4`, length `0xda00`) is copied by startup to RAM
  address 0. Code listed there actually executes from `RAM 0..0xda00`:
  `ram_addr = VA - 0x1e520c4`, and calls from flash into it appear as
  `0x02000000 + ram_addr`. Many calls from boot-RAM code back to flash wrap at
  25 bits; `pi32fw dis` prints nonsense targets for some of them, while
  objdump prints a relative displacement. Use wrap-aware resolution (the
  `branch_target()` in c2's `fw-re/sdk/*.py`, with
  `RAMBLK=0x1e520c4, RAMLEN=0xda00`), or treat boot-RAM functions as relocated
  and verify call targets manually.
- Note: device/HID descriptor offsets in `notes/02-controller-firmware-v255.md`
  are `app.bin` **file offsets**; note 02's HID descriptor offset list is
  already file offsets (e.g. file `0x2fdd5` = VA `0x1e2fe95`).

## 1. Tool workflow (verified commands)

```sh
source scripts/env.sh
APP=binaries/g7pro-official/extracted/controller-v255/dec/app.bin
TMP=/private/var/folders/44/gdcqspxd06564hftfz6y0_dc0000gn/T/opencode

# raw-image triage / base / regions
pi32fw info  "$APP"
pi32fw base  "$APP"                  # -> base 0x01e000c0 (from a pointer table,
                                     #    corroborated by pointer constants)
pi32fw map   "$APP" --base 0x1E000C0
pi32d --stats --base 0x1E000C0 "$APP"
pi32fw funcs "$APP" --base 0x1E000C0 --code-region 0x0:0x25800    > $TMP/funcs_0.txt
pi32fw funcs "$APP" --base 0x1E000C0 --code-region 0x32c00:0xac00 > $TMP/funcs_32.txt
pi32fw funcs "$APP" --base 0x1E000C0 --code-region 0x3dc00:0x1f800 > $TMP/funcs_3d.txt

# disassemble with pi32fw (hex immediates, resolved section calls):
pi32fw dis "$APP" --base 0x1E000C0 --region 0x0:0x25800       > $TMP/pi32fw_0.dis
pi32fw dis "$APP" --base 0x1E000C0 --region 0x32c00:0xac00    > $TMP/pi32fw_32.dis
pi32fw dis "$APP" --base 0x1E000C0 --region 0x3dc00:0x1f800  > $TMP/pi32fw_3d.dis

# ELF + JieLi objdump (decimal immediates, .text+offset call comments):
python3 $TMP/mkelf.py "$APP" $TMP/app.elf 0x1E000C0
pi32v2-objdump -d --triple=pi32v2 $TMP/app.elf > $TMP/app.dis   # 136,051 lines

# seed functions that are only reached indirectly (task/state-machine tables):
pi32fw funcs "$APP" --base 0x1E000C0 --code-region 0x3dc00:0x1f800 \
  --entry 0x1e486ee --entry 0x1e486ba --entry 0x1e48ba2 ...
```

Observed:
- `pi32d --stats --base 0x1E000C0`: 141,858 instructions, **137,920 decoded
  (97.22%)**, 3,938 unknown; widths 2/4/6 B = 92,640 / 44,452 / 4,766.
- `pi32fw base`: `0x01e000c0` from pointer table(s) around `0x2b3c4`/`0x2e5d8`.
- `pi32fw funcs` found 561 (`0:0x25800`), 217 (`0x32c00:0xac00`), 413
  (`0x3dc00:0x1f800`) call-target-seeded functions. It **misses functions that
  are only referenced as data/task entry pointers** (e.g. `main` at
  `0x1e486ee` was not in the default list; `app_core` task entry `0x1e48ba2`
  and application state machine `0x1e0baa4` were also missed). Passing
  `--entry <addr>` (or `--elf` with a symbol file) fixes this; I seeded them
  manually.
- `mkelf.py` (c2 `fw-re/mkelf.py`) creates a minimal ELF with `e_machine=0xF1`;
  `pi32v2-objdump` accepts it. `pi32fw dis` is often easier (hex immediates,
  resolved call targets) but:
  - linear sweep mis-decodes `tbb`/`tbh` inline jump tables as instructions /
    `<unknown>` (very visible in `joypadtask` at `0x1e19768`, `0x1e0ff38`,
    etc.) — treat bytes after `tbb`/`tbh` as data and decode tables separately;
  - boot-RAM block code is listed at its flash VA; call targets into flash can
    be wrong without the 25-bit wrap fix.
- `pi32fw strings --refs` did not report xrefs in this build (JSON
  `referenced_by` empty for sampled strings). Workarounds used:
  - c2 `fw-re/sdk/strxref.py` copied to temp with `XIP = 0x1E000C0`
    (objdump listing, decimal immediates, tracks `rN = rM + imm`),
  - c2 `callsites.py` copied with
    `RAMBLK, RAMLEN = 0x1E520C4, 0xDA00`,
  - small temp scripts scanning `pi32fw` listings for hex immediates and
    `base+offset` patterns.
- `pinscan.py` needs the firmware's `gpio2reg` and helper addresses; those were
  not identified in this pass, so it returned nothing with defaults. The
  inline port writes in the main init routine were decoded directly from the
  listing instead (see §4.1).
- `sfrscan.py` works on the objdump listing with
  `include_lib/driver/cpu/br23/asm/br23.h`: 934 register accesses written.
  Useful for finding driver blocks (JL_IIC, JL_UART, JL_MCPWM, JL_SPI1,
  JL_ADC, JL_PLED, JL_IOMAP), but function names are only nearest-prologue
  guesses without symbol matching.
- Large generated listings (`app.dis`, `app.elf`, `pi32fw_*.dis`, funcs dumps)
  are only under `$TMP/.../opencode/` and were not added to the repo.

## 2. Startup, `main`, `app_core`, applications and tasks

### Entry sequence (`0x1e000c0`)

Observed (pi32fw/objdump agree):
1. `call 0x1e486ba` — early init taking the boot argument pointer in `r0`
   (`0x1e486ba..0x1e486ee`): copies 8 bytes from `r0+4` into RAM `0xe220+16`,
   stores fields from `[r0]` into RAM `0xe220+...` (boot/clock info struct),
   touches `JL_P33`.
2. Set `sp = ssp = 0xe210`.
3. Zero loop `0xe260 .. 0x21f48` (length `0x13ce8`). (A preceding copy loop
   has `r2 = 0` length and is a no-op; another zero loop has `len = 0` and is
   also a no-op.)
4. **Copy boot-RAM block** `0xda00` bytes from flash VA `0x1e520c4` to RAM
   address `0x0`.
5. `icfg &= 0xfffffcff`.
6. `call 0x1e1f2ce` and `call 0x1e111c2` — both are stubs (`rts`, and
   `mov r0,#0; rts` respectively) in this image.
7. `r0 = 0x1e486ee; goto r0` — enter `main`.

### `main` at `0x1e486ee` (`0x1e486ee..0x1e48ba2`)

- Calls `0x0200b2e2` (SDK init in boot-RAM alias), sets up RAM caps/heap-ish
  structures, calls `0x1e47994`, `0x1e47930`, `0x1e51d26`, `0x1e51d32`,
  `0x1e51f1a` (P33/SPI init), timer init `0x1e48388`, `0x1e4c81e`, etc.
- At `0x1e48b8a..0x1e48b92`: `task_create` (`0x1e47f4e`) with
  `r0=0x1e48ba2` (entry), `r1=0`, `r2="app_core"` (`0x1e27dac`).
- Then `0x0200b2ee`, `0x02001538`, and the idle loop:
  `0x1e48b9e: idle; goto 0x1e48b9e`.

### `task_create` wrapper (`0x1e47f4e`) and task config table (`0x1e26534`)

`0x1e47f4e` matches SDK `task_create(task_fn, arg, name)`: it scans a
12-byte-stride table at `0x1e26534`, matches the name, and calls
`0x0200abb2` (task create) with:
`prio = byte[+4]`, `core = byte[+5]`, `stack_size = half[+6]`,
`qsize = half[+8]` (layout matches `struct task_info` in SDK `task.h`).

Confirmed table entries (name, prio, core, stack words?, qsize; fields loaded
directly by `0x1e47f4e`):

| name | addr of entry | prio | core | stack | qsize |
|---|---|---:|---:|---:|---:|
| `app_core` | `0x1e26534` | 1 | 0 | 0x200 | 0x80 |
| `sys_event` | `0x1e26540` | 7 | 0 | 0x100 | 0 |
| `btctrler` | `0x1e2654c` | 4 | 0 | 0x200 | 0x100 |
| `btstack` | `0x1e26558` | 3 | 0 | 0x200 | 0x200 |
| `systimer` | `0x1e26564` | 7 | 0 | 0x100 | 0 |
| `audio_dec` | `0x1e26570` | 6 | 0 | 0x200 | 0x80 |
| `audio_enc` | `0x1e2657c` | 4 | 0 | 0x100 | 0x80 |
| `usb_msd` | `0x1e26588` | 3 | 0 | 0x400 | 0x200 |
| `usb_audio` | `0x1e26594` | 4 | 0 | 0x100 | 0x100 |
| `mic_src` | `0x1e265a0` | 4 | 0 | 0x100 | 0x80 |
| `aec` | `0x1e265ac` | 2 | 0 | 0x200 | 0x80 |
| `joypadtask` | `0x1e265b8` | 3 | 0 | 0x200 | 0x100 |
| `keyscantask` | `0x1e265c4` | 4 | 0 | 0x200 | 0x100 |
| `hw_i2c_task` | `0x1e265d0` | 5 | 0 | 0x100 | 0x80 |

Task creation sites observed:
- `app_core` entry `0x1e48ba2`, created in `main` at `0x1e48b92`.
- `sys_event` entry `0x1e47d5a`, created at `0x1e47c58`.
- `systimer` entry `0x1e484e4`, created at `0x1e483ac`.
- `joypadtask` entry `0x1e17360`, created at `0x1e0d1ba` (inside `dongle` app
  `APP_STA_START` handler `0x1e0baa4`), name string `joypadtask` (`0x1e27e72`).
- `hw_i2c_task` entry `0x1e1299a`, created at `0x1e0dfec` (same init path),
  name string `hw_i2c_task` (`0x1e27f44`).
- `keyscantask` entry `0x1e1e846`, created at `0x1e12a28` (function
  `0x1e12a0a`), name `keyscantask` (`0x1e27f5c`).
- `btstack` entry `0x1e0fefe`, created at `0x1e12aa0`.
- `btctrler` entry `0x1e3480e`, created at `0x1e34558` (tail call into
  `task_create`), name `btctrler` (`0x1e27dc7`).

### Registered applications (`.app` section) — confirmed

Two `struct application` records exist in the boot-RAM image region:
- `0x1e5e8ac`: name `"dongle"` (`0x1e27b4c`), `ops = 0x1e26524`.
- `0x1e5e8cc`: name `"idle"` (`0x1e2584e`), `ops = 0x1e2652c`.

Ops tables (confirmed from pointers + call convention):
- `0x1e26524`: `{ state_machine = 0x1e0baa4, event_handler = 0x1e0e1d0 }`
- `0x1e2652c`: `{ state_machine = 0x1e0e1e8, event_handler = 0x1e0e1fe }`

`0x1e0baa4` is the huge **`dongle` application start/init handler**
(`0x1e0baa4..0x1e0e02a`): `r1` = `app_state` (1 = `APP_STA_START`,
5 = `APP_STA_DESTROY`; matches SDK `app_core.h`), `r2` = `struct intent *`
(checks `[r2+4] == 1`). On START it runs most pad init (power-on checks, RGB
init, hjc723 UART, pin configuration, VM/flash reads, joypadtask and
hw_i2c_task creation) and ends at `0x1e0e026`. `0x1e0e1d0`/`0x1e0e1e8` are
tiny event/state stubs; `0x1e0e1e8` handles `intent action == 2` by calling
`0x0200af3e`.

### `app_core` task (`0x1e48ba2..`)

- Prologue `add sp,#-0x164`; calls init table `0x1e4a5e4` = `[0x1e1f2c4,
  0x1e47bf8, 0x1e4a20a, 0x1e49416]` (bitwise note: loop in code steps `r4` from
  `0x1e4a5e4` to `0x1e4a5f0`, then calls `0x1e49416` from `0x1e4a5f0`).
  - `0x1e1f2c4`: `push rets; call 0x1e32fb0; return` (small init hook).
  - `0x1e47bf8`: creates/initializes a queue/list structure and creates the
    `sys_event` task (entry `0x1e47d5a`).
  - `0x1e4a20a`: SDFILE/config mount setup; calls `0x1e4a162` and logs
    `[Debug]: [SDFILE]sdfile mount failed!!!` (`0x1e2dffa`, xref at
    `0x1e4a2b8`) on failure; uses `/mnt/sdfile` config paths.
  - `0x1e49416`: walks an init table at `0x1e4a5fc..0x1e4a644` (stride 0x18)
    and calls function pointers.
- Logs `[BOARD]Power init : %s` built from string base `0x1e279d0` +
  `__FILE__` `board_ac695x_demo.c` (`0x1e2fb04`) at `0x1e48bde..0x1e48bea`.
- Clock/power/board init (`0x1e48bee..`): PC3 input config, `0x1e0606e`,
  `0x1e05fe0`, etc.; reads VBG/VBAT via ADC `0x1e08158`, logs
  `vbat_adc_value`/`vbg_adc_value` (`0x1e48f36`, `0x1e48f7c`); reads config
  records via `0x1e4933e` (IDs `0x65`, `0x25a`, `0x259`, `0x25c`, `0x25d`,
  `0x66`, `0x68`, `0x25f`); calls `0x1e3ebbe`, `0x1e49a08`; initializes
  `PWM_LED` (`0x1e491ca..0x1e49242`, `JL_PLED` @ `0x1e5200`, PA5 output) and
  more init-table calls.
- **Main loop** at `0x1e4929e`: `r0 = sp; call 0x0200b364; if r0 != 0xd repeat;
  call 0x1e4a55e; goto 0x1e4929e` (task message loop; `0x0200b364` is the
  SDK queue-pend API).

## 3. JOYPADTASK region

- **Task entry / region**: `0x1e17360..` through the next function at
  `0x1e1dd9c` (big handler + helpers; task body occupies `0x1e17360..0x1e19756`
  plus helper routines in `0x1e198..0x1e1dd..`).
- Task body loop is at `0x1e19756`:
  `add r0,sp,#8; call 0x0200b132; jne r0,#0xd,loop; lw r0,[sp+8]; ...`
  converts the message type (`r5 = 0xffbfffff`, i.e. subtract `0x400001`) and
  accepts message IDs **0x400001..0x400019** (25 entries), then branches via
  `tbb r0` at `0x1e19768` to per-message handlers. The inline jump table
  bytes after `0x1e19768` are mis-disassembled by linear tools; decode the
  table separately (next RE step).
- **Task queue post helper**: `0x0200a928` (boot-RAM listing `0x1e5c9ec` ->
  `0x1e5c940`) is called throughout GameSir code with
  `(r0=task name, r1=Q_USER|msg_id, r2=argc, r3=argv)`, matching SDK
  `os_taskq_post_type()` in `os_api.h`. (Call signature inference; high
  confidence.)
- Observed posts to `joypadtask` include:
  - `0x1e0d1c8` -> event `0x400001` (from init, immediately after creating the
    task),
  - `0x1e0ba80` -> `0x400003`, `0x1e0ed14` -> `0x400006`, `0x1e0ee4c` ->
    `0x400008`, `0x1e0ee84` -> `0x400005`, `0x1e0b5a4` -> `0x40000b`,
    `0x1e12c4c` -> `0x40000c`, `0x1e0d1c8` -> `0x400001`, etc. Strings
    `[Info]: [JOYPADTASK]...` (`0x1e2c302..0x1e2f549`) label several of these
    events (sleep, BT pair/connect, l2cap connect init, HCI init over, etc.).
- A high-value message handler path at `0x1e191de..0x1e19210` calls the
  hardware input scan + processing:
  `0x1e13110`, `0x1e1315c`, **`0x1e08d00`**, `0x1e16d6c`, `0x1e16e18`,
  `0x1e131e4`, `0x1e13462`, `0x1e16ebc`, `0x1e142c4`.
- Many key-mask consumers live in `0x1e1b8..0x1e1bd` (combos/report assembly),
  reading RAM index `0x176` from base `0xf980` (see §4.2).

## 4. Hardware bring-up, drivers, modes (map)

### 4.1 Board init and explicit GPIO configuration

- Main board/pad init is in the `dongle` app START handler **`0x1e0baa4`**
  (with `app_core` task `0x1e48ba2` doing earlier clock/power/config setup and
  `main` doing SDK init). `0x1e0beaa..0x1e0c0b8` contains a direct sequence of
  port register bit operations. Registers:
  `JL_PORTA=0x1e5000`, `JL_PORTB=0x1e5040`, `JL_PORTC=0x1e5080`,
  `JL_PORTD=0x1e50c0`; fields `OUT+0, IN+4, DIR+8, DIE+0xc, PU+0x10, PD+0x14`.
  SDK `gpio.h` enum: `GPIO_OUT=0, GPIO_IN=1`.
- Decoded writes (address order; some pins are touched again elsewhere, so
  treat as observed setup, not final pin function):

| VA | Pin | Registers changed (decoded) |
|---|---|---|
| `0x1e0beaa` | PA15 | PU=1, PD=0, DIR=in, DIE=1 |
| `0x1e0beba` | PB1 | PU=1, PD=0, DIR=in, DIE=1 |
| `0x1e0beca` | PB2 | PU=1, PD=0, DIR=in, DIE=1 |
| `0x1e0bef8` | PB11 | PU=1, PD=0, DIR=in, DIE=1 |
| `0x1e0bf08` | PB3 | PU=0, PD=0, DIR=in, DIE=0 (analog input) |
| `0x1e0bf18` | PB10 | PU=0, PD=0, DIR=in, DIE=0 (analog input) |
| `0x1e0bf28` | PA12 | PU=0, PD=0, DIR=in, DIE=0 (analog input) |
| `0x1e0bf38` | PD5 | PU=0, PD=0, DIR=out, DIE=1, OUT=0 |
| `0x1e0bf4c` | PC1 | PU=1, PD=0, DIR=in, DIE=1 |
| `0x1e0bf5c` | PC2 | PU=1, PD=0, DIR=in, DIE=1 |
| `0x1e0bf6c` | PA11 | PU=0, PD=1, DIR=in, DIE=1 (pull-down input) |
| `0x1e0bf7c` | PA2 | PU=0, PD=1, DIR=in, DIE=1 (pull-down input) |
| `0x1e0bf8c` | PC0 | PU=1, PD=0, DIR=in, DIE=1 |
| `0x1e0bfb8` | PB9 | PU=1, PD=0, DIR=in, DIE=1 |
| `0x1e0bfc8` | PC7 | PU=1, PD=0, DIR=in, DIE=1 |
| `0x1e0bfd8` | PB8 | PU=0, PD=0, DIR=in, DIE=1 |
| `0x1e0bfe8` | PA4 | PU=0, PD=0, DIR=in, DIE=1 |
| `0x1e0bff8` | PA5 | PU=0, PD=0, DIR=in, DIE=1 |
| `0x1e0c008` | PA7 | PU=0, PD=0, DIR=in, DIE=1 |
| `0x1e0c018` | PA13 | PU=0, PD=0, DIR=in, DIE=1 |
| `0x1e0c028` | PC4 | PU=0, PD=0, DIR=in, DIE=0 (digital disabled) |
| `0x1e0c038` | PA8 | PU=0, PD=0, DIR=in, DIE=1 |
| `0x1e0c048` | PA6 | PU=0, PD=0, DIR=out, DIE=1, OUT=0 |
| `0x1e0c06c` | PA10 | PU=0, PD=0, DIR=in, DIE=0 (analog input) |
| `0x1e0c07c` | PB5 | PU=1, PD=0, DIR=in, DIE=1 |
| `0x1e0c08c` | PC3 | PU=0, PD=0, DIR=in, DIE=1 |
| `0x1e0c09c` | PA14 | PU=0, PD=0, DIR=out, DIE=1, OUT=1 |
| `0x1e0c0b0` | PA1 | PU=0, PD=0, DIR=out (OUT not changed here) |

Earlier in the same function at `0x1e0bc48` PC4 is set input + pull-up +
digital-in (`PU=1, PD=0, DIR=in, DIE=1`), then SPI1 (`0x1e1d00`) is
configured at `0x1e0bc72..0x1e0bcc0`; PC4 is later changed at `0x1e0c028`.
Follow control flow before treating any pin state as final.

Other board setup in `app_core` task `0x1e48ba2`:
- `0x1e48bee..0x1e48c00`: PC3 (bit 3) PU=0, PD=0, DIR=in, DIE=1.
- `0x1e48d2c..0x1e48f4e`: ADC VBG/VBAT reads (`0x1e08158`) and logging.
- `0x1e491ca..0x1e49242`: `pwm led init ...` / `[PWM_LED] clock`: clears
  `JL_PLED` (`0x1e5200`) CON0..CON3, sets CON3 bits `0x10|0x40`; configures PA5
  as output high (PU/PD/DIE bits set, DIR cleared) at `0x1e4922c..0x1e49242`.
- Board debug log format `[Info]: [BOARD]Port index %d` (`0x1e2af2e`),
  `[BOARD]Power init : %s` (`0x1e2b505`) are good string anchors.

Note: these pin directions are confirmed register-level writes; **which
physical component each pin serves on the G7 Pro is not yet confirmed** except
where a driver string/function ties to it (below).

### 4.2 Buttons / key scanning

- **Main input scan: `0x1e08d00`** (1368 instructions; `pi32fw funcs` entry
  `sub_01e08d00`). This is the routine that fills the raw button word at
  RAM `0xf980 + 0x5d8` (index `0x176<<2`), and also calls stick/trigger
  processing (below).
  - Reads port inputs through `r6 = 0x1e5000` (PORTA base): `[r6+4]` =
    PORTA IN, `[r6+0x44]` = PORTB IN, `[r6+0x84]` = PORTC IN, and rewrites
    PU/PD/DIR registers to switch scan phases.
  - `0x1e08d0e` clears the key word (`[0xf980+0x5d8] = 0`), `0x1e08d14`
    clears the next word (`+0x5e0`? index +3 -> 0x179).
  - Sets key-word bits conditionally (`or [r5+0x5d8], bit`), e.g. observed
    direct mappings: `[PORTB IN & 0x2] -> bit 17`, `[PORTB IN & 0x4] -> bit 16`,
    `[PORTA IN & 0x8000] -> bit 14`, `[PORTC IN & 0x1] -> bit 24`; many bits
    come through scan-phase helpers `0x1e08b76` (reads P33 register via
    `0x02000058` with `r0=0x8098`, bit-select) and `0x1e08b92` (drives scan
    lines on PORTA/B/C/D), so a full bit -> button table needs the scan phases
    decoded (open).
  - `0x1e091cc..0x1e091d8` also handles a `PB9`/`PB?`/`PA?` group and writes
    second key word at `0xf980+0x5e4`.
- **Keyscan task**: entry `0x1e1e846`; loop at `0x1e1e868` waits on
  `0x0200b132`, handles messages `0x4000c8`/`0x4000ca`, allocates 0x800/0x200
  buffers via `0x1e0932a`/`0x1e12f16`. Its exact relation to `0x1e08d00`
  (whether it owns a timer/queue that drives the scan or is auxiliary) is an
  open item; `0x1e191f8` (inside joypadtask) is a confirmed caller of
  `0x1e08d00`.
- Debug/power-on key names: strings at `0x1e29675` `power on Cross press`,
  `power on square press` (`0x1e29a11`), `power on Triangle press`
  (`0x1e29e7d`), `power on PS press` (`0x1e28cf9`), `power on Share press`
  (`0x1e2968b`), `power on Options press` (`0x1e29bb9`), `power on L1 press`
  (`0x1e28d0c`), `power on R1 press` (`0x1e28d1f`) are referenced inside
  `0x1e0c386..0x1e0c450` in the `dongle` START handler, by testing raw key
  bits `0x38,0x40,0x3c,0x44,0x48,0x4c,0x100000` of the same word
  (`[0xf980 + r4<<2]`, `r4=0x176`). Names are PS-style shared naming; do not
  assume G7 Pro labels.
- Also `[JOYPADTASK]` logs at `0x1e2cc67` (`wire pc set:USB_PC`) and
  `0x1e2d437` (`wire xbox set:USB_XBOX`).

### 4.3 Sticks (hjc723 external chip / processing)

- Strings: `hjc723 uart_dev_open() ...` (`0x1e2a860`, log call at
  `0x1e0be78`), `hjc723 uart false` (`0x1e28c87`, ref `0x1e0be90`),
  `hjc723 uart success` (`0x1e2932f`, ref `0x1e0be94`).
- Setup code `0x1e0be38..0x1e0be9c` in `0x1e0baa4` builds a UART platform
  data struct on stack (`0xff`, 3, buffer `0xf980+0x169c`, 0x40, 4, 1,
  ~941176 baud constant `0xe5c78`, callback-ish fields) and calls
  **`0x1e074b2`** (`uart_dev_open`), storing handle at `[0xf980+0x5a6*4]`.
  This is the same external stick chip family used on GameSir C2; confirm on
  G7 Pro hardware (pins/protocol not yet extracted).
- Stick processing routine **`0x1e0865e`** (1304 instructions) with
  `ScanStickInit` log at `0x1e08740`; constants include center `0x2000`,
  range `0x3ffe`, ±`0x1333`; does per-axis averaging/calibration and is called
  from `0x1e08d00` with state pointers at `0xf980+0x150c` and `0xf980+0x155a`
  (left/right stick). `>>>>>>>>>>>>>>Stick Err` string at `0x1e29de7`
  (ref in boot-RAM block near `0x1e56330`).
- `0x1e0853a` is a separate axis/radius helper used by the stick routine.
- Open: G7 Pro's TMR sticks could use the same hjc723 UART or onboard
  ADC; the hjc723 UART open and analog pin configs are both present in stock
  code. Resolve by tracing which data feeds the report axes and checking
  hardware.

### 4.4 ADC / triggers / battery / hall inputs

- **ADC read helper**: `0x1e08158` takes channel in `r0`, writes
  `JL_ADC->CON` (`0x1e3100`) with channel bits `<<8 | 0x6e`, sets bits
  `0x10|0x40`. `0x1e08130`/`0x1e0814c` are interrupt/control helpers.
- **ADC scan IRQ handler**: boot-RAM listing **`0x1e53a90`** (runtime RAM
  offset `0x19cc`), `push {psr,rets,reti}`, reads `JL_ADC->RES` (`+4`), stores
  it into the `0xf980` state area, then starts next conversion via
  `0x01c5a21c` (wrap-aware call) with channels seen: `0x9`, `0x6`, `0xf`,
  `0x50000f`. Logs `power scan adc over!!` (`0x1e29a3f`, ref `0x1e53b3a`) and
  `vbg adc value err!!!!!` (`0x1e29cf2`, ref `0x1e53b52`).
- Init/read sites: `0x1e0c0fc..0x1e0c14a` ("adc scan not over!!" `0x1e25b68`
  ref `0x1e0824a`, `0x1e082aa`), and app_core init VBG/VBAT reads
  `0x1e48d2c..0x1e48f4e` (`adc_read` calls at `0x1e48d32`, `0x1e48e22`,
  `0x1e48e42`, `0x1e48f02`, `0x1e48f4e`).
- Analog/no-pull pins observed in §4.1: **PB3, PB10, PA12, PA10, PC4**. On
  the C2 (same shared GameSir codebase) PB3/PB10 are the hall triggers
  (AD_CH_PB3=6, AD_CH_PB10=9); here the same two channel numbers appear in the
  scan IRQ, so **likely G7 Pro hall triggers are PB3/PB10**, but this is
  inferred, not yet proven by report-path tracing. Need to map ADC slot ->
  trigger field and check calibration/rest values.
- `adc_sr:%d,%d` string at `0x1e28104` referenced at `0x1e4eac0` (RTC/audio
  or other ADC path; inspect if needed).

### 4.5 IMU (qmi8658 / lsm6ds) and I2C/auth

- Strings: `qmi8658 err!` (`0x1e281e3`, ref `0x1e0a81e`), `lsm6ds3 err!`
  (`0x1e281d5`, ref `0x1e0a82e`), `lsm6dsvd err!` (`0x1e2837f`, ref
  `0x1e0a834`), `bmi423 chip_id = 0x%x`, `scs3308tr chip_id = 0x%x`,
  `bmi423 ok!`, `scs3308tr ok!` (shared IMU support list).
- **I2C bus init**: function `0x1e07ffa` (labels `iic_isr_init\n` at
  `0x1e080e8`); sfrscan shows it configures `JL_PORTB` pins 4 and 6 (`HD`,
  pulls), `JL_IOMAP->CON1`, and `JL_IIC` (`0x1e2400`). (Matches C2's hwiic
  PB4/PB6 but confirm G7 Pro pins from this code path.)
- I2C transactions: `0x1e093ae`, `0x1e094ca`, `0x1e095d4`, `0x1e09808`,
  `0x1e09af6` etc; timeout logs `hw iic read sensor over time` (`0x1e25a4f`,
  ref `0x1e09abc`) and `hw iic write sensor over time` (`0x1e25a30`, ref
  `0x1e09b9a`).
- `hw_i2c_task` entry `0x1e1299a` (created at `0x1e0dfec`) runs the polling
  loop, calling `0x01e11eba`; also uses event codes `0x40012c`/`0x40012d`.
- **Sensor probe/init**: function starting `0x1e0a046` (probe/select) with
  error branches at `0x1e0a81e..0x1e0a838`; `0x1e0a8b8` is an I2C helper.
  Actual chip on G7 Pro still needs confirmation (likely QMI8658 as on other
  GameSir boards, but strings prove only that multiple drivers are compiled
  in).
- **SCC / PS auth chip path**: `0x1e09566` with `scc_read_timeout`
  (`0x1e25a83`), `0x1e09678` with `scc_0xffffffff` (`0x1e28253`), and
  `scc_cmd_load`, `SCC_Data_Proc`, `SLS52OneWayAuthTestReady` strings suggest
  the PS4/PS5 security chip handling is present (shared code); note as
  lead/open question for hardware whether G7 Pro populates it.

### 4.6 Rumble motors / MCPWM

- Driver: MCPWM base `0x1e3000`; helpers:
  - `0x1e07a00`: walks a table at `0xf980+0xf2e4` (27 bytes = 9 entries × 3)
    configuring 9 PWM objects via `0x1e07946`; resets state and calls
    `0x1e079cc`.
  - `0x1e07ad2`: timer/channel register lookup (`TMR0_CON..TMR5_CON`,
    `CH0_CON0..CH5_CON0` at `0x1e3000..`).
  - `0x1e07b88`: MCPWM configuration (logs `[MCPWM] mcpwm clk`, `pwm_ch`,
    `tmr`, `con0`, `MCPWM_CON0`, `pwm ch%d_con0/con1`; strings at
    `0x1e29ab2..0x1e2de3a`).
  - `0x1e07946`: SPI-like/timebase helper? (touches JL_SPI1/ADR/CNT; actually
    used by LED? verify).
- Motor control wrappers near `0x1e0acf0` (sets PWM via `0x1e07b46`/
  `0x1e07b68`) and **`0x1e0ad08`** (sets channel pairs and logs
  `close motor pwm` at `0x1e0ad20`, string `0x1e25c1e`). Initialization calls
  in `0x1e0b4da..0x1e0b4f2` set channels (0,0),(2,2),(4,4),(1,1).
- Sleep path `0x1e0b39a` logs `[SLEEP]start enter sleep` (`0x1e2bf9a`),
  closes motor port at `0x1e0b546` (`motro port close`, string `0x1e28b24`),
  calls `0x1e0acd8`/`0x1e0ad08`; `motro` is a GameSir typo in stock strings.
- Actual motor pins/timer channels still to extract (look at arguments passed
  into `0x1e07b88`/`0x1e0acf0` and `JL_MCPWM` channel tables).

### 4.7 LEDs (SPI RGB + PWM LED controller)

- `rgb spi_isr_init` (`0x1e28a28`, ref `0x1e0be14`) and
  `rgb led spi init over` (`0x1e298e6`, ref `0x1e0be30`) in `dongle` init:
  `0x1e0be1c` calls `0x01e479b4` with `r0=0xf, r1=3, r2=0x1e11c14` (timer/IRQ
  registration); `0x1e11c14` is an ISR stub that sets `JL_SPI1->CON`
  (`0x1e1d00`) bit `0x4000` and clears state at `0xf980+0x524`.
  `0x1e11bf0` computes a 3-byte CRC/XOR table (`0x1e26a58`) for LED data
  framing; `0x1e11c3c..` is a state helper; `0x1e11bf0`/`0x1e11460` handle
  SPI1 transfers.
- `rev rgb data!` (`0x1e257f7`, ref `0x1e00cfe`) and `set rgb ctrl %d %d`
  (`0x1e29090`, ref `0x1e02d80`) are in USB/GIP HID
  config-command handlers (RGB data/control from host app), not the low-level
  LED SPI driver.
- Separate **PWM LED** path in app_core init: `pwm led init ...` (`0x1e491ca`),
  `[PWM_LED] clock` (`0x1e4921e`), using `JL_PLED` (`0x1e5200`) and PA5
  output config (`0x1e4922c..`). Also `PWM_LED` logs at `0x1e2e628`.
- Open: which physical LED groups map to SPI1 vs PLED vs PA5; player LED
  bit mapping.

### 4.8 Config storage: VM/syscfg, SDFILE/BTIF/cfg_tool

- **VM/syscfg dispatcher**:
  - **`0x1e4933e(item_id, buf, len)`** read; special-cases item `0x66`
    (6-byte BT MAC: validates non-zero and compares with `0xe220+0x20` MAC).
  - **`0x1e492b0(item_id, buf, len)`** write.
  - Handler tables around `0x1e4a5fc..0x1e4a644` (stride 0x18; services
    IDs ranges), `0x1e4a614`/`0x1e4a62c`.
  - Observed item IDs at boot (`0x1e48fb0..0x1e4919a`): `0x65` len 32
    (serial/device string?), `0x25a` len 2, `0x259` len 1, `0x25c` len 0x48,
    `0x25d` len 0x1d, `0x66` len 6 (MAC), `0x68` len 1, `0x25f` len 9.
  - Joypad init reads items `9` (len 1), `6` (len 5), `7` (len 3), `8` (len 3)
    at `0x1e0d0b0..0x1e0d4d0` with log strings `read vm ok0` (`0x1e280c3`),
    `read vm ok11` (`0x1e281f1`), `read vm ok 12` (`0x1e2839d`),
    `read vm ok 13` (`0x1e283ac`), and `read vm fail...` variants.
- **SDFILE / partitions**:
  - `0x1e49436` open path, `0x1e49494` find/read, `0x1e49504` mount/prepare
    (`mnt/sdfile/app/btif` at `0x1e29220`, xrefs `0x1e4951c`/`0x1e49666`/
    `0x1e4976c`), `0x1e49624` read file, `0x1e49716` reads
    `mnt/sdfile/app/cfg_tool.bin` (`0x1e2a9e8`, ref `0x1e49724`/`0x1e4972e`)
    and BTIF.
  - `[Debug]: [SDFILE]sdfile mount failed!!!` (`0x1e2dffa`, ref `0x1e4a2b8`).
  - `0x1e4a162`/`0x1e4a20a` are sdfile init in `app_core`.
- **Flash key/config strings** (shared GameSir flash record layer):
  `read flash self bt addr base` (`0x1e2ac64`, ref `0x1e0d1fc`),
  `read flash host 2.4G addr` (`0x1e2a2b0`, ref `0x1e0d2ee`),
  `read flash SoftResetFlagBuf` (`0x1e2a95c`), `read flash xinput link key 1/2`
  (`0x1e2acbb`/`0x1e2acd8`), `read flash xinput host bt addr1/2`
  (`0x1e2b3c1`/`0x1e2b3e1`), `bt writer flash` (`0x1e287bc`/ref `0x1e12b76`),
  `bt writer flash over` (`0x1e2973b`/ref `0x1e12c2c`), `read mcu flash`
  (`0x1e285b8`/ref `0x1e0d0a4`),
  `flash capacity = 0x%x`. Much of this lives in the `0x1e17360` joypad region
  / BT stack.
- `cfg_tool.bin` is a separate 900-byte blob in the extracted dir; path string
  `mnt/sdfile/app/cfg_tool.bin` is referenced in the SDFILE reader.

### 4.9 USB modes and descriptor selection

- **Device descriptor selection function `0x1e00d6a`** (called from
  `0x1e0171a`, `0x1e02514`, `0x1e0dbb2`, `0x1e17340`, `0x1e18764`): fills an
  18-byte descriptor buffer from a table of descriptors based on RAM flags at
  `0xf980+0x580, 0x588, 0x58c, 0x32c, 0x41c, 0x420`:
  - flag `0x580 != 0` -> descriptor at `0x1e264d1` (file `0x26411`), VID
    `0x3537`, PID `0x5437` (`0x1e00d5e` copies 18 bytes at `0x1e00d5e..`).
  - else base `0x1e28866` (file `0x287a6`, PID `0x1022`), offsets:
    - `0x588 != 0` -> `+0xfc` = `0x1e28962` (file `0x288a2`, PID `0x100a`)
    - `0x58c != 0` and `0x32c != 0` -> `+0x36` = `0x1e2889c` (file
      `0x287dc`, PID `0x0158`)
    - `0x58c != 0` and `0x32c == 0` -> `+0x24` = `0x1e2888a` (file `0x287ca`,
      PID `0x1003`)
    - `0x41c == 0` and `0x420 != 0` -> `+0x10e` = `0x1e28974` (file `0x288b4`,
      PID `0x6700`)
    - default `+0` = `0x1e28866` (PID `0x1022`).
  All are VID `0x3537`, bcdDevice `0x0255`.
- Note: `notes/02` device descriptor table matches these file offsets.
- **HID report descriptors (file offsets; VA = base + off)** confirmed by
  `probes/hid_desc_scan.py` and raw bytes:
  - Android/BT composite: gamepad `0x2fc72` (VA `0x1e2fd32`), keyboard
    `0x2fdd5` (`0x1e2fe95`), consumer `0x2fe1c` (`0x1e2fedc`), mouse
    `0x2fe36` (`0x1e2fef6`), vendor `0x2fe7c` (`0x1e2ff3c`).
  - Second composite set (likely wired HID variant): consumer `0x30627`,
    gamepad `0x3065a`, keyboard `0x306bb`, mouse `0x306fd`.
  - Xbox-style: `0x30450` (283 B), `0x3084e` (334 B), `0x30d5b` (356 B),
    `0x3101a` (442 B), `0x312df` (334 B), `0x315c7` (442 B); plain 78-byte
    `0x2f521`.
  - Code around `0x1e038a2` (function `sub_01e0379c`) references descriptor
    base `0x1e2fc8c` (file `0x2fbcc`, VA of `0x2fbcc`) and adds offsets
    `+0x209` etc, so descriptor selection/feature handling is in this
    USB-HID handler family; exact mode -> descriptor mapping still open.
  - SDP name/record table (not report descriptors): `0x1e3004c` (`HORIPAD
    STEAM`), `0x1e3013c` (`Xbox Bluetooth Gamepad`), `0x1e3022c` (`Game Pair
    Mode`), `0x1e3031c` (`GameSir-G7 Pro`) with selection code at
    `0x1e0eb38..0x1e0ec5c` and `0x1e10b0a..0x1e10b42`.
- Strings `unsupported usb mode %x, fall back to GIP` (`0x1e2d0cc`),
  `xinputhid app mode` (`0x1e28f50`), `xinput app mode` (`0x1e28701`),
  `android mode change ` (`0x1e294d3`) mark mode-switch handlers.

### 4.10 Bluetooth modes, SDP names, GIP / XInput / HID

- Task ownership: `btctrler` entry `0x1e3480e` (string
  `[Info]: [BTCTRLER]>>>btctrler_task_init<<<` at `0x1e2d545` referenced at
  `0x1e3452e`), `btstack` entry `0x1e0fefe` (message dispatcher; `tbb` at
  `0x1e0ff38`, `0x0200b132` wait loop). HCI/version logs `[HCI_DEV]-Version`
  (`0x1e2d59f`), `[BTCTRLER]` logs, `btctrler_task_init`, and CPU lib string
  `V1.0.0_CPU-@20250317` at `0x1e46c2b` (file `0x46b6b`).
- Mode strings and xrefs:
  - `set bt mode=%x` (`0x1e284c6`, ref `0x1e0d734`),
  - `read bt mode=%x,%x %x` (`0x1e29a6d`, ref `0x1e0d3e2`),
  - `wireless pc` / `wire xinput` / `wireless ps4` / `wire android` /
    `wire xbox one` / `wireless 24g Mode` refs clustered around
    `0x1e0c306..0x1e0e198` (`dongle` app init/state logic),
  - `wire xobx start xinput mode` (`0x1e2ab08`, ref `0x1e180ce`),
  - `xinputhid Xbox Mode Change!` (`0x1e2ab99`, ref `0x1e18484`),
  - `xinputhid Xinput Mode Change!` (`0x1e2afaa`, ref `0x1e18594`),
  - `wire change xinputhid mode!` (`0x1e2ab7c`, ref `0x1e18c80`),
  - `android mode change ` (`0x1e294d3`, ref `0x1e03484`),
  - `xinput app mode` (`0x1e28701`, ref `0x1e033ac`),
  - `xinputhid app mode` (`0x1e28f50`, ref `0x1e0182a`).
- **GIP/XInput handler code**:
  - `sub_01e017a8` at `0x1e017a8` (198 insns, contains `xbox_gip_upload`
    string `0x1e25783` ref `0x1e01872` and `xinputhid app mode` ref
    `0x1e0182a`);
  - `sub_01e02b18` at `0x1e02b18` (270 insns, contains `xinput app mode`,
    `android mode change`, `set rgb ctrl` ref);
  - `sub_01e052d4` / `sub_01e054d6` at `0x1e052d4`/`0x1e054d6` contain xbox
    mode strings and `0x1e2f990` references;
  - GIP parameter log strings: `GIP_UpStream_ACK=%d` (string `0x1e29248`),
    `GIP_RX_PARA0=%d` (string `0x1e286bd`), `GIP_PARA0=%d` (string
    `0x1e28149`), `GIP_Host_Fragment_offset=%d` (string `0x1e2aa3d`). Their
    code xrefs are in the **boot-RAM block** at listing VAs `0x1e540fa`
    (RAM `0x2036`), `0x1e54614` (RAM `0x2550`), `0x1e54cd6` (RAM `0x2c12`),
    `0x1e54cc4` (RAM `0x2c00`);
  - `xbox_gip_upgrade_enter` (`0x1e29c62`) referenced at `0x1e02f20`;
    `xbox crc error %x %x` (`0x1e29599`, ref `0x1e0fb82`);
    `xbox_upgrade_mode=%d` (`0x1e2952b`, ref `0x1e0c1fa`).
  - Remember boot-RAM code runs at RAM offset, not flash VA; map functions
    there with the relocation rule in §1.
- **Vendor handshake/config**: `gamesirappenc NULL` (`0x1e27df7` / ref?),
  `GIP_PARA...`, `XGIP10` (`0x1e2c952`), `GameSir-G7 ProIS XBOX Mode`
  (`0x1e2811f`, refs `0x1e045a2`/`0x1e0cf8e`), `Game Pair Mode` / `GameSir-G7
  Pro` SDP names (`0x1e282e9`, `0x1e282f8`, refs in init/BT paths). Mode
  machine/config protocol is shared with other GameSir BR23 products.

### 4.11 2.4 GHz dongle link

- Strings/xrefs:
  - `power on set bt 24g mode` (`0x1e2a2ca`, ref `0x1e0d6ec`),
  - `bt 24g start l2cap connect` (`0x1e2a7d4`, ref `0x1e1050a`),
  - `Enter 24G Carrier Output Mode` (`0x1e2af0c`, ref `0x1e0c48c`),
  - `24G Carrier Mode enter sleep` (`0x1e2ae3c`, refs `0x1e17826`/`0x1e17aa8`),
  - `read flash host 2.4G addr` (`0x1e2a2b0`, ref `0x1e0d2ee`),
  - `dongle rx xbox device id ok` (`0x1e2aace`, ref `0x1e10e50`),
  - `[Info]: [DONGLE]App Start - HCI` (`0x1e2b840`, ref `0x1e0df6e`),
  - `[Info]: [DONGLE]APP_STA_DESTROY` (`0x1e2bb7b`, refs `0x1e0bb5e`/etc),
  - `wireless pc/ps4/ps5 status init` (`0x1e2b526`), `wireless power param
    set` (`0x1e2a05a`, ref `0x1e48c3c`).
- The controller app includes both dongle-style app-state strings and the
  shared `dongle` application (`0x1e5e8ac` name `dongle`), so controller and
  dongle firmware come from the same GameSir source tree. Need to isolate
  which paths are active on the G7 Pro controller (e.g. `24g` L2CAP/2.4G
  role) vs compiled-in shared code; the beacon/pairing path is a lead, not yet
  proven on the controller hardware.

## 5. Confirmed vs inferred vs open

**Confirmed (direct static evidence):**
- Base `0x1e000c0`; code layout; boot-RAM block copy `0x1e520c4`, len `0xda00`.
- Entry sequence, `main` `0x1e486ee`, `app_core` entry `0x1e48ba2`, task table
  `0x1e26534` names/params, `task_create` wrapper `0x1e47f4e`.
- Two registered apps (`dongle` @ `0x1e5e8ac` ops `0x1e26524`; `idle` @
  `0x1e5e8cc` ops `0x1e2652c`); `0x1e0baa4` is `dongle` state machine START
  handler.
- `joypadtask` entry `0x1e17360`, message loop `0x1e19756` dispatching
  0x400001..0x400019 via `tbb` table `0x1e19768`; input scan caller
  `0x1e191f8`.
- Input scan `0x1e08d00` writes key mask at `0xf980+0x5d8`; port register
  access pattern; helper `0x1e08b76`/`0x1e08b92`.
- Explicit pin configuration sequence in §4.1 (register effects).
- hjc723 UART open `0x1e074b2` called from `0x1e0be38`; stick processing
  `0x1e0865e`/`ScanStickInit`; ADC read helper `0x1e08158`/ADC IRQ `0x1e53a90`
  with channels 6/9/0xf/0x50000f; I2C init/logs and qmi8658/lsm6ds error
  strings; MCPWM driver/logs and motor close `0x1e0ad08`; RGB SPI init/ISR
  `0x1e0be14`/`0x1e11c14`; PWM LED init `0x1e491ca`.
- VM/syscfg read/write `0x1e4933e`/`0x1e492b0` + boot item IDs; SDFILE paths
  and functions; `board_ac695x_demo.c` path and build date.
- USB device descriptor selector `0x1e00d6a` and all 6 VID/PID descriptors;
  HID report descriptor offsets (re-verified by `hid_desc_scan.py`).
- GIP/XInput/HID log strings and handler regions (`0x1e017a8`, `0x1e02b18`,
  boot-RAM GIP code).

**Inferred / hypotheses (do not treat as facts):**
- PB3/PB10 as G7 Pro hall triggers (matches C2/shared code and analog pin
  config + ADC channels 6/9, but report-path link not traced).
- hjc723 UART drives TMR/Hall sticks on G7 Pro (driver open + stick
  processing present, but actual data source not traced/measured).
- QMI8658 is the populated IMU (string/driver exists, hardware not checked);
  I2C pins likely PB4/PB6 from `0x1e07ffa` but not cross-checked against G7
  Pro PCB.
- Motor outputs/PWM channels/pins and LED pin mapping not yet resolved.
- 2.4G path active on controller vs shared/dongle code not distinguished.

**Open questions (see also prioritized next steps):**
- Exact key-mask bit -> physical button mapping across scan phases.
- Key scan phases/timing and role of `keyscantask` vs `0x1e08d00` caller.
- Trigger ADC slot allocation/calibration fields; trigger end-stop/PR pins?
- IMU chip/address, SCC/auth chip presence, I2C bus pins.
- Rumble motor pin/channel mapping and duty/level table.
- RGB LED SPI pin mapping, PWM LED output pins, player LED bit map.
- Exact HID descriptor selection per USB/BT mode and endpoint layout.
- Flash layout/partition offsets used by SDFILE/VM on G7 Pro (VM/BTIF/PRCT/
  cfg_tool); compare full-flash backup.
- Does controller firmware support 24G proprietary carrier or only BT to
  dongle; which code paths run on G7 Pro?

## 6. Prioritized next RE steps (pin map / drivers / HID table)

1. **Pin-map automation**: find `gpio2reg` + the six `gpio_set_*` helper
   addresses in this image (scan for `JL_PORTx` base-computation pattern, or
   build an SDK `sdk.elf` and run `sdkmatch.py` / compare helper shapes), then
   adapt `pinscan.py` (`--gpio2reg`, `--helpers`, `--ramblk 0x1e520c4 0xda00`)
   and record every pin setup with address/confidence.
2. **Decode the key scan completely**: parse `0x1e08d00` scan phases
   (`0x1e08b92` cases) and `0x1e08b76` P33 reads; enumerate key-word bits and
   correlate with `power on <name> press` handler bits at `0x1e0c386..` and
   HID report maps. Cross-check by toggling one button on stock hardware and
   observing a debug log/UART if available.
3. **Trace trigger + stick data path**: follow `0x1e53a90` ADC slot store ->
   `0x1e08d00` trigger/stick fields -> HID report (XInput/HID/gamepad
   descriptor fields). Confirm whether sticks come from hjc723 UART or ADC and
   identify their pins/baud/frame format.
4. **IMU / I2C / SCC**: inspect `0x1e0a046` probe sequence (addresses/IDs),
   `0x1e07ffa` pin mapping, and SCC functions `0x1e09566/0x1e09678`; read the
   actual chip IDs from a live unit if possible (debug UART or I2C scan from a
   non-invasive test).
5. **HID descriptor/mode table**: for each descriptor VA (file offsets
   `0x2f521..0x315c7`) find the mode-selection branch that writes its pointer
   into the USB/BT HID interface struct; trace writers of RAM flags
   `0xf980+0x580/0x588/0x58c/0x32c/0x41c/0x420`; confirm with live
   `lsusb`/`hidraw` report descriptors in each mode.
6. **USB/BT report builders and GIP**: decompile `0x1e017a8`, `0x1e02b18`,
   boot-RAM GIP functions (remember RAM relocation) and the `joypadtask`
   switch handlers; locate the vendor config command parser (`0x3c/0x05`,
   `gamesirappenc`) and profile/remap tables.
7. **Build SDK symbol reference**: build `apps/hid`/`apps/spp_and_le` in
   `third_party/fw-AC63_BT_SDK` to produce `cpu/br23/tools/sdk.elf`, then run
   c2 `sdkmatch.py` (with our `--ramblk 0x1e520c4 0xda00`) to auto-name SDK
   functions (GPIO/UART/I2C/MCPWM/SPI/USB/BT); keep GameSir-specific addresses
   (joypad/state machine/config) manual.

## 7. Quick address index (VA = 0x1e000c0 + file off)

| item | VA | notes |
|---|---|---|
| entry | `0x1e000c0` | `call 0x1e486ba`; boot-RAM copy `0x1e520c4` len `0xda00` |
| `main` | `0x1e486ee` | creates `app_core` |
| `app_core` task | `0x1e48ba2` | init table + main loop `0x1e4929e` |
| `dongle` app ops | `0x1e26524` | state machine `0x1e0baa4`, event `0x1e0e1d0` |
| `idle` app ops | `0x1e2652c` | state `0x1e0e1e8`, event `0x1e0e1fe` |
| task table | `0x1e26534` | 14 tasks, selected by `0x1e47f4e` |
| `joypadtask` entry | `0x1e17360` | msg loop `0x1e19756`, `tbb 0x1e19768` |
| keyscan entry | `0x1e1e846` | created at `0x1e12a28` |
| hw_i2c task entry | `0x1e1299a` | created at `0x1e0dfec` |
| btstack / btctrler | `0x1e0fefe` / `0x1e3480e` | entries |
| input scan | `0x1e08d00` | key mask `0xf980+0x5d8` |
| key scan helpers | `0x1e08b76`, `0x1e08b92` | P33 read / scan-line config |
| stick processing | `0x1e0865e` | `ScanStickInit` `0x1e08740` |
| hjc723 UART open | `0x1e074b2` (call at `0x1e0be80`) | strings `0x1e28c87`/`0x1e2932f` |
| ADC read / IRQ | `0x1e08158` / boot-RAM `0x1e53a90` (RAM `0x19cc`) | channels 6/9/0xf/0x50000f |
| I2C init / read | `0x1e07ffa` / `0x1e093ae`.. | `iic_isr_init` `0x1e080e8` |
| IMU probe/errors | `0x1e0a046`, refs `0x1e0a81e/82e/834` | qmi8658/lsm6ds strings |
| MCPWM driver | `0x1e07a00`, `0x1e07ad2`, `0x1e07b88` | motor close `0x1e0ad08` |
| RGB SPI init / ISR | `0x1e0be14` / `0x1e11c14` | SPI1 `0x1e1d00` |
| PWM LED init | `0x1e491ca` | `JL_PLED 0x1e5200`, PA5 |
| VM read / write | `0x1e4933e` / `0x1e492b0` | item IDs, backend tables `0x1e4a5fc..` |
| SDFILE paths | `0x1e49504`, `0x1e49624`, `0x1e49716` | BTIF / cfg_tool |
| USB descriptor select | `0x1e00d6a` | 6 device descriptors, PIDs 5437/1022/1003/0158/100a/6700 |
| SDP records | `0x1e3004c`, `0x1e3013c`, `0x1e3022c`, `0x1e3031c` | HORIPAD STEAM / Xbox BT / Game Pair / G7 Pro |
| GIP/XInput handlers | `0x1e017a8`, `0x1e02b18`; boot-RAM code xrefs `0x1e540fa`.. | strings/logs |
| 2.4G strings | refs `0x1e0d6ec`, `0x1e1050a`, `0x1e0c48c`, `0x1e17826` | 24g mode/L2CAP/sleep |

*End of note 07.*
