# Stock controller firmware v2.55 — RE map & workflow

Target: GameSir G7 Pro controller, stock firmware **JS_3103_DV v2.55**.
Image: `binaries/g7pro-official/extracted/controller-v255/dec/app.bin`
- sha256 `aaa9b8f29fc4025f426d6acd5d813d59da7c83d45a590eadf3ffeae9edda49c9`
- size 391,684 B (`0x5fa04`), XIP base/entry `0x01E000C0` (confirmed by `pi32fw base`)
- build date string `Nov 25 2026` at VA `0x1e27fa4` (file `0x27ee4`)

Status: second-pass static map (2026-12-19): board pin-init sequence and the
main button scan (`0x1e08d00` + phase helper) are decoded register-by-register
(§4.1/§4.2); other sections remain a first-pass map. **No code was executed on
hardware for this pass**; all findings are from static disassembly/strings/data.
Confidence labels below are explicit.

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
- **pi32 conditional/bit-test semantics verified by compiling test cases**
  with the same `pi32v2-clang -mcpu=r3` (use vendor `pi32v2-objdump` output;
  `pi32fw` misprints some of these):
  - `20 ea <imm8> <mask8>` block and `30 ea <imm8> <mask8>` block:
    `20 ea` runs the then/else block when `(reg & mask) == 0`; `30 ea` runs it
    when `(reg & mask) != 0` (vendor objdump prints this correctly; `pi32fw`
    prints both as `!= 0`). `ifcnt`/`elsecnt` = halfword-1 bits 14-15 / 12-13
    (`then` count = `ifcnt+1`, `else` count = `elsecnt`).
    The **low nibble of the first byte is the tested register**: `20 ea` tests
    `r0`, `22 ea` tests `r2` (likewise `30`/`32` for the `!= 0` form). This
    resolves the `22 ea 80 ec` at `0x1e16e88`: it is
    `if ((r2 & 0x4000) == 0)` (hw1 `0xec80` -> then 4 insns, else 2 insns);
    vendor objdump polarity is correct, `pi32fw` is not.
  - `a1 19` = `r1 &= r2` (verified by assembling `r1 &= r2` directly);
    `a9 19` = `r1 = ~r2`, `8c 19` = `r4 = ~r0`. `pi32fw` misprints `a1 19`
    as `not r1, r2`; trust vendor objdump for this encoding.
  - 4-byte short bit-test branch `50 e8 <b2> <b3>`: mask =
    `1 << (b3 >> 3)`, **sense = bit1 of `b3`** (`b3 & 2` set -> branch when
    `(reg & mask) != 0`; clear -> branch when `(reg & mask) == 0`). Example:
    `50 e8 63 5a` = bit 11 (`0x800`), branch if set; `50 e8 04 08` = bit 1
    (`0x2`), branch if clear.
  - Short conditional branches `00 44` branch when `r0 == 0`, `80 44` branch
    when `r0 != 0` (both verified with clang `-O0`).
  - `tbb`/`tbh` inline jump tables: entry × 2 relative to the address
    immediately after the table instruction (treat table bytes as data).
  - `uextra(r,p:k,l:1)` is 0-based bit extraction; `jmnz`-style `50 e8` mask is
    computed as above (`last byte >> 3` is the bit index).
- **Known pi32d / SLEIGH (Ghidra/Ghidra-Kuna) / pi32fw decoder bugs** — always
  cross-check with vendor `pi32v2-objdump` (`app.dis`) for these forms; run
  `pi32emu --divergences` to list the spec/vendor disagreements the toolchain
  authors know about:
  - `lb.z eregA,[eregB+imm]` (group 7, `ins0011=0xe50`, bytes `50 ee .. ..`):
    SLEIGH uses 12-bit immediate `(imm2427<<8)|imm1619`; hardware/vendor use
    **8-bit** `(imm2427<<4)|imm1619` (same nibble layout as `sb`/`lb.z ++`).
    Example: `50 ee d2 0a` is vendor `b[r13+162]` = `b[0xf980+0xa2]` (profile
    index `0xfa22`), pi32d/Ghidra/Kuna print `+0xa02`; `50 ee 03 0a` is
    `b[+163]` vs `+0xa03`. Vendor max offset observed 246, none > 255.
  - `sb eregA,[eregB+imm8]` (group 7, `ins0411=0xe5`, `52 ee .. ..`): SLEIGH
    declares 3-bit `eregAl` instead of 4-bit `eregA`, so writes from r8–r15
    print truncated as `r(reg&7)` (e.g. `52 ee 71 c0` is vendor
    `b[r7+1]=r12`, pi32d/pi32fw print `r4`; `52 ee 25 a0` = `b[r2+5]=r10`,
    they print `r2`).
  - 4-byte `jmnz` bit test (`progflow.sinc:675`, `ins0412=0x85`, e.g.
    `59 e8 2e b2`): SLEIGH masks bits 9..15 as a bitmask and hard-codes
    `!= 0`; vendor reads a **bit index** in hw1 bits 11..15 and sense in bit 9
    (key1 bit22 in §4.12). pi32d prints `jmnz r9,#0x59` (wrong).
  - Indexed memory operands (`sh r1,[r13+r0]`): pi32d/pi32fw omit the element
    scaling `<<1`/`<<2` (`h[r13+r0<<1]`, `w[r13+r0<<2]`); vendor objdump is
    correct.
  - Boot-RAM callers: pi32d/pi32fw/Kuna print unrelocated raw call targets
    (`0x1c6....` / `sub_1c6....`). Real target = `(raw - 0x1e520c4) mod
    0x2000000`; if the result is `< 0xda00` it is a RAM address whose runtime
    alias is `0x02000000+addr`. Use `$TMP/callsites_g7.py` `branch_target`
    (note: the raw pseudo-target can be `+0xc0` off due to the `0x1e000c0`
    vs `0x1e00000` base difference; `branch_target` uses the formula above).
  - `pi32fw dis --region A:L` takes **file offset:length** (VA =
    `0x1e000c0+file_offset`), so a flash VA must have `0xc0` subtracted.
  - `pi32emu --divergences` prints the known spec-vs-vendor disagreements
    (movz sign-extension, `ifs`, 4-byte bit tests, etc.).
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

### 4.0 PCB / package identification (photos + datasheets)

Not derived from firmware; recorded here because it constrains the pin map.

- **Board**: `SL-3103A-main-V1.22` (public issue #14), 24 MHz crystal per that
  report; MCU package **QFN52 6x6 mm, 52 pins (13 flat pads per side)**, no
  gull-wing leads. Initial vision QFN32/8-pins-per-side count was wrong and was
  corrected on enhanced crops (`visioncrops/followup_mcu_*.png`).
- **MCU marking**: JieLi logo + `XC1` (sideways); a faint second marking line
  is present but illegible in the photo (character count/shape consistent with
  `BP2M514` from issue #14). Stock firmware `CHIP_NAME=AC695X`,
  `CHIP_VERSION=A,B,D,E,G`, `FLASH_SIZE=1M` (1 MiB verified via UBOOT dump,
  flash ID `0xcd7114`).
- **Commercial family match: AC6354B-class AC635N QFN52** (audio-less sibling
  of AC695N). Public JieLi AC6354B datasheet (V1.0, 2021-06-02) confirms
  QFN52 6x6 and its pin table exposes all pins stock firmware touches:
  PA0-15 (incl. PA10, PA13-15), PB0-11, PC0-5/7, PR0/PR1, PC4=ADC10,
  PA10=ADC3, etc. Counter-candidates rejected:
  - AC6954C QFN52/LQFP52: no PA10, PA13, PA14, PA15, has PD2/PD3,
    PC7=MIC_BIAS; incompatible with the stock key matrix/UART/ADC map.
  - AC6956C QFN32 4x4: lacks most key-matrix/I2C/SPI/UART pins.
  - AC6951C/AC6351D LQFP48: lack PA13-15 (and are LQFP, not QFN).
  - AC6354B QFN52 has no bonded PD5, yet stock writes PORTD bit5 at
    `0x1e0bf38`; same unbonded/other-board leftover class as other PD bits.
  - Datasheet does not state flash capacity; AC695N table lists 1 M-byte
    (8 Mbit) parts for this family, matching the unit's 1 MiB. Exact order
    suffix remains open.
- **Other visible parts**:
  - 8-pin DFN/USON next to right-stick housing: AOS (Alpha & Omega) logo
    `4C57AN`, line 2 `2518`; power MOSFET/load switch, **not flash/EEPROM**
    (`visioncrops/followup_8pin_*.png`).
  - SOT-23 near center screw marked `2TY` (likely S8550 PNP transistor).
  - Small square 14/16-pin LGA/QFN in board center below Share: IMU
    (marking illegible; firmware probe table suggests QMI8658 at 0x6a).
  - Two large `100 10V FVK` 100 uF/10 V SMD capacitors near bottom center.
  - No external SPI NOR flash, crystal, 24C64 EEPROM or SCC/auth package
    visible in the three front-view photos; likely under stick housings,
    behind board, or internal to the MCU. No legible test pads/debug UART
    silkscreen in these views.
  - Official FCC Internal Photos PDF (FCC ID `2AF9S-G7PRO`, doc ID 8420178,
    3 pages, PDF sha256 `0b5c4e0486197af5c9bedb44ca0e96b610e170d42c854bf26f8e1402e29c0fa4`),
    page 1 (extracted via Jina screenshot, `visioncrops/fcc_g7pro_internal_p1.png`)
    shows the full top board + separated battery:
    - `GAMESIR` silkscreen below right stick; no board model/version on top
      (likely rear); MCU laser markings washed out at that photo distance
      (QFN footprint consistent with QFN52).
    - Connectors: USB-C top center, 3.5 mm audio jack bottom center, two
      white 2-pin rumble-motor connectors left/right, separate battery
      connector near left stick.
    - Battery label: 1200 mAh, 4.44 Wh, 3.7 V, date `2023.03.31`.
    - Several yellow SMD LEDs around Xbox button ring/below sticks; two
      100 uF caps near right stick; no separate top-side IMU, SPI flash,
      audio codec or motor-driver IC visible.
    - Pages 2-3 were not yet extracted locally (likely rear board views and
      the best remaining place to read 24C64/IMU/SCC/crystal/board silkscreen).

### 4.1 Board init and explicit GPIO configuration

- Main board/pad init is in the `dongle` app START handler **`0x1e0baa4`**
  (with `app_core` task `0x1e48ba2` doing earlier clock/power/config setup and
  `main` doing SDK init). Inside it: `r10 = 0x1e279d0` (string base),
  `r11 = 0xf980` (gamepad state base, set at `0x1e0be4c`), `r15 = 0x1e2b9e0`.
  `0x1e0beaa..0x1e0c0b8` is a direct sequence of port register bit operations
  (all decoded below from vendor objdump). Port bases/fields confirmed against
  SDK `br23.h`:
  - `PORTA=0x1e5000`, `PORTB=0x1e5040`, `PORTC=0x1e5080`, `PORTD=0x1e50c0`;
    each is 0x40 bytes apart, fields `OUT+0, IN+4, DIR+8, DIE+0xc, PU+0x10,
    PD+0x14, HD0+0x18, HD+0x1c, DIEH+0x20`.
  - SDK `gpio.h` enum: `GPIO_OUT=0, GPIO_IN=1`. Outputs normally also have
    `DIE=1`.
  - In this function `r5 = 0x1e5000` (PORTA base) and `r8 = 0x1e5084`
    (`PORTC.IN` pointer): `[r8+4]=PORTC.DIR`, `[r8+8]=PORTC.DIE`,
    `[r8+12]=PORTC.PU`, `[r8+16]=PORTC.PD`, `[r8+0x3c]=PORTD.OUT`,
    `[r8+0x44]=PORTD.DIR`, `[r8+0x48]=PORTD.DIE`, `[r8+0x4c]=PORTD.PU`,
    `[r8+0x50]=PORTD.PD`.

- **P33/PR helper pair used for PR0/PR1** (P33 registers accessed via SPI
  helpers `0x02000058` read / `0x020000a0` write; `0x8098=PR_IN`,
  `0x8099=PR_OUT`, `0x809a=PR_DIR`, `0x809b=PR_DIE`, `0x809c=PR_PU`,
  `0x809d=PR_PD`, `0x80a5=PR_PWR`; matches SDK `p33.h`):
  - `0x1e07856(pin)`: sets `R3_PR_DIR` bit = 1 (input; `c2` reference uses the
    same convention).
  - `0x1e07878(pin,val)`: sets/clears `R3_PR_PU` bit to `val`.
  - `0x1e078aa(pin)`: clears `R3_PR_PD` bit.
  - `0x1e078ce(pin,val)`: sets/clears `R3_PR_DIE` bit to `val`.
  - `0x1e08b76(pin)`: returns `(R3_PR_IN >> pin) & 1`.
  (`c2-open-firmware` uses `P33_CON_SET(R3_PR_DIR,n,1,1)` etc. for its PR0/PR1
  hall-trigger end stops, confirming bit=1 means input.)

- Decoded writes (address order; some pins are touched again elsewhere, so
  treat as observed setup, not final pin function):

| VA | Pin | Registers changed (decoded) |
|---|---|---|
| `0x1e0beaa` | PA15 | PU=1, PD=0, DIR=in, DIE=1 (pull-up digital input) |
| `0x1e0beba` | PB1 | PU=1, PD=0, DIR=in, DIE=1 (pull-up digital input) |
| `0x1e0beca` | PB2 | PU=1, PD=0, DIR=in, DIE=1 (pull-up digital input) |
| `0x1e0bedc` | PR0 | helper calls: DIR=1 (in), PU=1, PD=0, DIE=1 (pull-up digital input) |
| `0x1e0bef8` | PB11 | PU=1, PD=0, DIR=in, DIE=1 (pull-up digital input) |
| `0x1e0bf08` | PB3 | PU=0, PD=0, DIR=in, DIE=0 (analog input) |
| `0x1e0bf18` | PB10 | PU=0, PD=0, DIR=in, DIE=0 (analog input) |
| `0x1e0bf28` | PA12 | PU=0, PD=0, DIR=in, DIE=0 (analog input) |
| `0x1e0bf38` | PD5 | PU=0, PD=0, DIR=out, DIE=1, OUT=0 (output low) |
| `0x1e0bf4c` | PC1 | PU=1, PD=0, DIR=in, DIE=1 (pull-up digital input) |
| `0x1e0bf5c` | PC2 | PU=1, PD=0, DIR=in, DIE=1 (pull-up digital input) |
| `0x1e0bf6c` | PA11 | PU=0, PD=1, DIR=in, DIE=1 (pull-down digital input) |
| `0x1e0bf7c` | PA2 | PU=0, PD=1, DIR=in, DIE=1 (pull-down digital input) |
| `0x1e0bf8c` | PC0 | PU=1, PD=0, DIR=in, DIE=1 (pull-up digital input) |
| `0x1e0bf9e` | PR1 | helper calls: DIR=1 (in), PU=1, PD=0, DIE=1 (pull-up digital input) |
| `0x1e0bfb8` | PB9 | PU=1, PD=0, DIR=in, DIE=1 (pull-up digital input) |
| `0x1e0bfc8` | PC7 | PU=1, PD=0, DIR=in, DIE=1 (pull-up digital input) |
| `0x1e0bfd8` | PB8 | PU=0, PD=0, DIR=in, DIE=1 (digital input, no pull) |
| `0x1e0bfe8` | PA4 | PU=0, PD=0, DIR=in, DIE=1 (digital input, no pull) |
| `0x1e0bff8` | PA5 | PU=0, PD=0, DIR=in, DIE=1 (digital input, no pull) |
| `0x1e0c008` | PA7 | PU=0, PD=0, DIR=in, DIE=1 (digital input, no pull) |
| `0x1e0c018` | PA13 | PU=0, PD=0, DIR=in, DIE=1 (digital input, no pull) |
| `0x1e0c028` | PC4 | PU=0, PD=0, DIR=in, DIE=0 (analog input) |
| `0x1e0c038` | PA8 | PU=0, PD=0, DIR=in, DIE=1 (digital input, no pull) |
| `0x1e0c048` | PA6 | PU=0, PD=0, DIR=out, DIE=1, OUT=0 (output low at `0x1e0c060`) |
| `0x1e0c06c` | PA10 | PU=0, PD=0, DIR=in, DIE=0 (analog input) |
| `0x1e0c07c` | PB5 | PU=1, PD=0, DIR=in, DIE=1 (pull-up digital input) |
| `0x1e0c08c` | PC3 | PU=0, PD=0, DIR=in, DIE=1 (digital input, no pull) |
| `0x1e0c09c` | PA14 | PU=0, PD=0, DIR=out, OUT=1 (set twice; DIE not touched here) |
| `0x1e0c0b0` | PA1 | PU=0, PD=0, DIR=out (OUT and DIE not touched here) |

Summary by initial function:
- input pull-up digital: **PA15, PB1, PB2, PB11, PC1, PC2, PC0, PC7, PB9, PB5,
  PR0, PR1**
- analog input (no pull, DIE=0): **PB3, PB10, PA12, PC4, PA10**
- input pull-down digital: **PA11, PA2**
- input digital no pull: **PB8, PA4, PA5, PA7, PA8, PA13, PC3**
- output low: **PD5, PA6**; output high: **PA14**; output (state not set
  here): **PA1**

Earlier in the same function at `0x1e0bc48..0x1e0bc5a` PC4 is first set
input + pull-up + digital-in (`PU=1, PD=0, DIR=in, DIE=1`), then SPI1
(`0x1e1d00`) is configured at `0x1e0bc72..0x1e0bcc0` (plus an index table at
`r15=0x1e2b9e0`); PC4 is later changed to analog input at `0x1e0c028`.
Follow control flow before treating any pin state as final.

Other board setup in `app_core` task `0x1e48ba2`:
- `0x1e48bee..0x1e48c00`: PC3 (bit 3) PU=0, PD=0, DIR=in, DIE=1.
- `0x1e48d2c..0x1e48f4e`: ADC VBG/VBAT reads (`0x1e08158`) and logging.
- `0x1e491ca..0x1e49242`: `pwm led init ...` / `[PWM_LED] clock`: clears
  `JL_PLED` (`0x1e5200`) CON0..CON3, sets CON3 bits `0x10|0x40`; configures PA5
  as output high (PU/PD/DIE bits set, DIR cleared) at `0x1e4922c..0x1e49242`.
- Board debug log format `[Info]: [BOARD]Port index %d` (`0x1e2af2e`),
  `[BOARD]Power init : %s` (`0x1e2b505`) are good string anchors.

Note: these pin directions are confirmed register-level writes; the
peripheral owners are now mapped in §4.1.1 (from driver-specific code, not just
the generic pin init).

#### 4.1.1 Peripheral ownership map (decoded from drivers)

| Peripheral | Controller / pins | Evidence |
|---|---|---|
| Rumble motors (MCPWM) | `JL_MCPWM=0x1e3000`; ch0/timer0 **PA0 100 Hz**, ch1/timer1 **PB0 18 kHz**, ch2/timer2 **PB7 140 Hz**, ch4/timer4 **PA9 18 kHz** | init `0x1e07f16` ("motro init" `0x1e25c12`, callers `0x1e0c0da`/`0x1e0e8ec`); duty `0x1e07ad2` (`cmpl/ch = tmr_pr*duty/10000`, cached `0xf980+0x9bc+2*ch`); helpers `0x1e07a52/0x1e07a92/0x1e07b46/0x1e07b68`; wrapper `0x1e13a9a`; profile intensity bytes `[ptr+0x200..0x203]` mapped at `0x1e16ebc` (ch2←0xf8, ch0←0xfa, ch1←0xfc, ch4←0xfe); close `0x1e0acf0`, `0x1e0ad08` |
| RGB LED (SPI1) | **PC5 DO/MOSI**, PC4 CLK (IOMAP only; **PC4 is physically the mode-switch ADC input**, measured 2026-12-23, notes/21), PC3 DI/MISO, 6.7 MHz master | `0x1e07a00` stages 27-byte table at `0xf980+0xf2e4`, expands each byte MSB-first into 8 SPI bytes (`0xC0/0xFC`) in 216-byte buffer `0xf980+0x2520`, zeros `0xf980+0x25f8/25f9`, calls `0x1e079cc(len=218)`; `0x1e079cc` sets busy `b[0xf980+0x524]=1`, configures SPI1 `CON=0x1e1d00`, addr `0xf980+0x2520`, calls RAM helpers `0x1e535e0/0x1e535fc`; pins via IOMAP `CON1` `0x1e511c` bit4 + row `0x1e2da77` `{PC3,PC5,PC4}`; IRQ15 prio3 handler `0x1e11c14`; `0x1e07a3e` clears RGB table |
| PLED / status LED | **PA5** output high | app-core init `0x1e491ca..0x1e49242` clears `JL_PLED(0x1e5200)` `CON0..CON3`, sets `CON3 |= 0x10` then `CON3 |= 0x40` (=> `0x50`), P33 reg `0xa6=2`, `b[0xf980+0xadc+14]=4`, logs `[PWM_LED] clock = ...`, state `+13=5/+15=1/+12=1`, callback `[+16]=0x1e279d0+0x1f8`; notes: `0x1e0ad80` is **PMU LDO15 init**, not PLED |
| Sticks (hjc723 UART2) | **UART2 RX PA3** (`IO_PORTA_03`), TX unused (`tx=-1`), 470,588 baud requested (wire ≈500 kbaud, inferred) | `0x1e0be38..0x1e0be80` builds `uart_platform_data_t` at `sp+4`: `tx=-1`, `rx=3`, `rx_cbuf=0xf980+0x169c` size `0x40`, `frame_length=4`, `rx_timeout=1`, `isr_cbfun=0x4782` → boot-RAM VA `0x1e56846`, packed config `0xe5c78`; calls `0x1e074b2` (uart_dev_open), handle `[0xf980+0x1698]`; UART2 branch `0x1e07670..0x1e07746` base `0x1e2200`, IOMAP `0x1e5124` bit11, state `0xf980+0x244c`, callbacks `0x1e1f81a/836/8ce/980`, `CON0=0x3400`, IRQ20 prio3 handler `0x1e1f9ba`; baud `0x1e0727a`, OTCNT `0x1e0733e=0x1770`; ISR `0x1e56846` parses 4-byte frames `[ID,val_hi,val_lo,CRC8 poly 0x31 init 0]` (CRC helper RAM `0x01c63cb4`), IDs `0xAA=LX, 0x55=LY, 0xCC=RX, 0x33=RY`, stores `h[0xf980+0xb6f..0xb72]` (LY/RX inverted in `0x1e08d62`/`0x1e08e52`); stick processing `0x1e0865e` from `0x1e08d00` for states `0xf980+0x150c`/`0x155a`, center `0x2000`, span `0x3ffe`, ±`0x1333` |
| I²C bus (EEPROM / IMU / SCC) | **SCL PB4, SDA PB6**, 480 kHz | `0x1e07ffa` IOMAP `CON1` group 2, `JL_IIC=0x1e2400`, BAUD 480 kHz, IRQ22 prio3 handler `0x1e096c6`, flags `b[0xf980+0x52c]/+0x530`; helpers `0x1e099fc` read, `0x1e09af6` write; EEPROM **24C64** `0xa0/0xa1` (`0x1e09808` read, `0x1e0a8b8` write), sensor record EEPROM `0x1840` len 3 `{sensor_id<=0xc,0x6a,0xa6}` checked `0x1e0c884..0x1e0c94c`; IMU dispatcher `0x1e0a046(id)` table `0x1e0a06e` IDs `0..12` (0 QMI8658 0xd4, 1 LSM6DS3TR 0xd6, 2 LSM6DSVD 0xd6, 3 ICM42607C 0xd2, 4 LSM6DSOETR3 0xd6, 5 no-op, 6 BMI160 probe 0xd1, 7 BMI120 probe 0xd3, 8 ICM42670L 0xd2 reg75=0x63, 9 SCS3308TR 0xd6 reg0f=0x64, 10 BMI325 probe 0x45, 11 BMI423 0xd2, 12 BMI323 probe 0x43); SCC auth I²C `0x40` write/`0x41` read, CRC16 table `0x1e262c8`, routines `0x1e095d4/0x1e09666/0x1e096d0` |
| ADC / battery / dock | `JL_ADC->CON=0x1e3100`; slots 0..6 = **ch6 PB3, ch9 PB10, chA PC4, ch3 PA10, ch4 PA12, chF mux, 0x50000F VBAT**; **PA6 pedestal power enable active-high**; **PA8 dock/charge input** | `0x1e08158(ch)` writes `((ch<<8)&0xF00)|0x6E` then ORs `0x10|0x40`; scan start `0x1e08232`; ADC IRQ `0x1e53a90` reads RES `+4` → `h[0xf980+0x28e]` + slot copy `h[0xf980+0xab8+2*slot]`; channel table `0x1e2ee1c`; PA6 enable `0x1e0827c`/close `0x1e145cc`; PA8 dock/charge `0x1e14500` (`[PORTA+4]&0x100` vs stored `b[0xf980+0x90f]`); boot ADC `0x1e48d18..0x1e48f88` channels `0xf/0x70000F` and `0x50000F`, sums `h[0xf980+0xd0c]`, logs `vbg_adc_value`/`vbat_adc_value`; battery helper `0x1e082aa` |
| Power / sleep | `0x1e0ac9a..0x1e0ad7e` power-off/soft-reset/PMU helpers; `0x1e0b26e..0x1e0b396` soft power-off; `0x1e0b39a` sleep entry; `0x1e0b4d8` sleep teardown; `0x1e09566` soft reset (not SCC read) | decoded call graph; `0x1e0ad80` = PMU LDO15 init |

Corrections to earlier notes: `0x1e07a00` is RGB SPI bitstream staging
(not MCPWM init; the modified `mcpwm_init` is `0x1e07b88`), and `0x1e0ad80` is
PMU LDO15 init (not PLED).

### 4.2 Buttons / key scanning (decoded)

- **Main input scan: `0x1e08d00`** (called from `joypadtask` at `0x1e191f8`;
  `pi32fw funcs` entry `sub_01e08d00`). It fills two raw key words in the
  `0xf980` state: **key1 at `0xf980+0x5d8`** (dword index 374) and **key2 at
  `0xf980+0x5e4`** (dword index 377), alongside stick/trigger processing.
  - `r5 = 0xf980`; `r6 = 0x1e5000` (PORTA base); `r4 = r6+68 = 0x1e5044`
    (PORTB.IN pointer; `[r4+0]=PORTB.IN`, `[r4+64]=PORTC.IN`,
    `[r4+76]=PORTC.PU`, ...); `r7 = r4+64 = 0x1e5084` (PORTC.IN pointer inside
    the phase scan).
  - Prologue: clears key1 and key2, sets `b[0xf980+0x5e8]=1` and
    `b[0xf980+0x5ec]=1`, then configures **PA13** as output high
    (`PU/PD` clear, `DIR=0`, `DIE=1`, `OUT|=0x2000`) at `0x1e08d2e..0x1e08d3e`.
  - **Stick/trigger section** `0x1e08d42..0x1e08f22` (before keys):
    if `b[0xf980+0x628] == 0`, calls `delay(200)` (`0x1e03c52`) and jumps to
    the key pre-phase at `0x1e08f24`; otherwise calls `0x1e1e8b8`, stores
    `b[0xf980+0x99]`, and runs either the normal stick path
    (`0x1e0865e` on state at `0xf980+0x150c` / `0xf980+0x155a`; masked output
    stored at `h[0xf980+0x190..0x19e]`) or the alt path via boot-RAM
    `0x02003ca0` (with `0x1e0853a`), gated by `b[0x1ed4]`/`b[0x25fc]`,
    `b[0x213a]`, etc. The trigger field copies at `0xf980+0x19c/0x19e` are in
    this section too; see §4.4 for what still needs mapping.

- **Pre-phase direct key reads (`0x1e08f24..0x1e08f7a`)** — read before any
  scan phase; bits 14..18 of key1:
  - `PORTB.IN & 0x2` (PB1 **high**) -> key1 **bit17** (`0x20000`)
  - `PORTB.IN & 0x4` (PB2 **high**) -> key1 **bit16** (`0x10000`)
  - `0x1e08b76(0)` != 0 (PR0 **high**) -> key1 **bit15** (`0x8000`)
  - `PORTA.IN & 0x8000` (PA15 **high**) -> key1 **bit14** (`0x4000`)
  - enables pull-ups: PC0 (`PORTC.PU|=0x1`, `0x1e08f62`), PB9
    (`PORTB.PU|=0x200`, `0x1e08f66`), PC7 (`PORTC.PU|=0x80`, `0x1e08f6a`)
  - `PORTB.IN & 0x800 == 0` (PB11 **low**) -> key1 **bit18** (`0x40000`)
    (`50 e8 63 5a` jumps over it when PB11 is high)
  - Then a combo/feature gate (`0x1e08f6c..0x1e09258`, resolved):
    - PB11 high (`0x1e0903a`): clears `b[S+80]=0`, `b[S+0x428]=0`,
      `b[S+0x368]=0`; continues to normal phase scan at `0x1e09050`.
    - PB11 low (`0x1e08f74`): sets key1 bit18; proceeds only if `b[141]==6`
      and `b[0xf928]==0x11`, else normal scan.
    - `b[S+0x58c]!=0` path (`0x1e08f90`): if `b[S+0x428]!=0` normal;
      increments `b[S+80]`; `<70` normal; at `>=70`: if `b[S+0x35c]!=0`
      resets gate state (`0x1e08fc2..0x1e09012`, logs `SystemStatus=%d`,
      sets `b[S+0x16]=2`, `b[S+0x18]=0`, `b[S+0x1d]=2`, `b[S+0x1e]=25`,
      clears several flags, `b[S+0x368]=1`); if `b[S+91]==1` calls
      `0x1e054b2`, clears `b[S+91]`/`b[S+150]`, sets `b[S+0x368]=1`; latches
      `b[S+0x428]=1` (`0x1e0924c`), then normal scan.
    - `b[S+0x58c]==0` path (`0x1e0920a`): requires
      `(b[0x588]|b[0x41c]|b[0x420]) & 1 != 0` and `b[0x428]==0`; increments
      `b[S+80]`; `<70` normal; if `b[S+150]==1` clears `b[S+150]`/`b[S+91]`;
      latches `b[S+0x428]=1`.
    - `b[S+0x368]` reader `0x1e5a938` (GIP PID `0x0158` report): nonzero
      suppresses dirty update; if 0 and `b[S+0x36c]!=b[S+0x23]` and
      `b[S+0x18]==0`, sets `b[S+0x16]=7`, `b[S+0x23]=b[S+0x36c]`.
    - `b[S+0x35c]=1` is set at `0x1e54828` on boot-RAM GIP command 4
      (`"host set sys off"`, `0x1e2893e`), calling `0x1e0621e`,
      `0x1e0b5c8(14)`, `0x1e09566`. Role inferred: host GIP sys-off /
      report-state reset gate during Xbox start.

- **Scan-line setup helper `0x1e08b92(phase)`** — `tbb r1` table at
  `0x1e08ba2` bytes `03 16 31 54 81` -> cases:
  | phase | case VA | driven line = output low | other test lines | PA13 |
  |---:|---|---|---|---|
  | 1 | `0x1e08ba8` | PB8 (DIR=out, DIE=1, OUT=0) | PA4, PA5, PA7 analog (DIR=in, DIE=0, PU=PD=0) | out high |
  | 2 | `0x1e08bce` | PA4 | PB8, PA5, PA7 analog | out high |
  | 3 | `0x1e08c04` | PA5 | PB8, PA4, PA7 analog | out high |
  | 4 | `0x1e08c4a` | PA7 | PB8, PA4, PA5 analog | out high |
  | 5 | `0x1e08ca4` | (none; PB8/PA4/PA5/PA7 all analog) | — | out **low** |
  Each case ends with `r0 = 20; goto 0x1e03c52` (delay 20) via the common
  tail at `0x1e08cfa`.

- **Key1 (`[0xf980+0x5d8]`) full bit map** (all reads are gated by the current
  phase; `low` = pin is 0, `high` = pin is 1):

  | bit | mask | source | polarity / phase |
  |---:|---|---|---|
  | 0 | `0x1` | PC0 | low, phase 2 (`0x1e090b0..0x1e090c2`) |
  | 1 | `0x2` | PR1 (helper `0x1e08b76(1)`) | low, phase 2 |
  | 2 | `0x4` | PB9 | low, phase 2 |
  | 3 | `0x8` | PC7 | low, phase 2 |
  | 4 | `0x10` | PC0 | low, phase 4 (`0x1e09116..0x1e09120`) |
  | 5 | `0x20` | PR1 | low, phase 4 |
  | 6 | `0x40` | PC1 | low, phase 5 |
  | 7 | `0x80` | PC2 | low, phase 5 |
  | 8 | `0x100` | PC0 | low, phase 5 |
  | 9 | `0x200` | PB9 | low, phase 5 |
  | 10 | `0x400` | PR1 | low, phase 5 |
  | 11 | `0x800` | PC7 | low, phase 5 |
  | 12 | `0x1000` | virtual (trigger processing `0x1e16dba` sets it) | — |
  | 13 | `0x2000` | virtual (trigger processing `0x1e16de4` sets it) | — |
  | 14 | `0x4000` | PA15 | **high**, pre-phase |
  | 15 | `0x8000` | PR0 | **high**, pre-phase |
  | 16 | `0x10000` | PB2 | **high**, pre-phase |
  | 17 | `0x20000` | PB1 | **high**, pre-phase |
  | 18 | `0x40000` | PB11 | **low**, pre-phase |
  | 19 | `0x80000` | PB9 | low, phase 3 |
  | 20 | `0x100000` | PC7 | low, phase 3 |
  | 21 | `0x200000` | PC7 | low, phase 1 |
  | 22 | `0x400000` | PC7 | low, phase 4 |
  | 23 | `0x800000` | (unused) | — |
  | 24 | `0x1000000` | PC0 | low, phase 1 |
  | 25-27 | — | (unused) | — |
  | 28 | `0x10000000` | PB9 low phase 4, **OR** (`dword[0xf980+0x1bf0]!=0 && h[0xf980+0x1cc4]!=0`) | (`0x1e09134..0x1e0915c`) |
  | 29 | `0x20000000` | PR1 | **low**, phase 1; also clears `b[0xf980+0x5e8]=0` |
  | 30 | `0x40000000` | PB9 | **low**, phase 1; also clears `b[0xf980+0x5ec]=0` |
  | 31 | `0x80000000` | (unused) | — |

- **Key2 (`[0xf980+0x5e4]`)**: bit0 = PA11 **high** (`PORTA.IN & 0x800`),
  bit1 = PA2 **high** (`PORTA.IN & 0x4`), both read after phase 5 at
  `0x1e091cc..0x1e091e4`.

- **Cleanup (`0x1e091e8..0x1e09208`)**: clears pull-ups on PC0 (PORTC.PU
  bit0), PB9 (PORTB.PU bit9), PC7 (PORTC.PU bit7); configures PA13 as output
  low (`PU/PD` clear, `DIR=0`, `DIE=1`, `OUT &= ~0x2000`).

- **Polarity (confirmed from scan code `0x1e08d00` / init `0x1e0beaa..0x1e0bef8`)**:
  bits 0-11, 19-24 and 28-30 are set when the scanned pin is **low**
  (pull-up matrix); bits 14-17 are set when PA15/PR0/PB2/PB1 read **high**
  (`PORTA.IN & 0x8000`, `0x1e08b76(0)!=0`, `PORTB.IN & 0x4`, `PORTB.IN & 0x2`);
  bit 18 is set when PB11 reads **low** (`PORTB.IN & 0x800 == 0`). All five
  are configured as digital inputs with pull-up (`DIR=in, PU=1, PD=0, DIE=1`).
  Consumers treat key1 bit=1 as pressed. Live diagnostics image (PA1 low)
  confirm idle `scan: pre=0x10` (PB11 high only; PA15/PR0/PB2/PB1 low during
  the PA13-high pre-phase), A press → raw bit14, and raw capture of
  LB/RB/L3/R3/View/Menu/Home/M bits 4/5/6/7/19/20/18/22; B/X/Y
  (bits 15/16/17) remain stock-decoded labels. Driving PA1 high forces
  `raw1=0x3c000`/`logical=0xf00` and pulls I2C PB4/PB6 low — see notes/08
  live sections; `0x1e07900(1)` clears PORTA.OUT bit1 so PA1 is output LOW
  after board init. Key2 bits are active-high. (Power-on debug names below
  are PS-style shared labels; physical G7 Pro mapping is in the table below.)

- **Physical/labeled key mapping (decoded/cross-checked):**
  | item | key1/key2 | meaning |
  |---|---|---|
  | ID7 | key1 bit6 (PC1 low phase5) | **L3 / left-stick click** (XInput mode6 byte2 bit `0x40`) |
  | ID8 | key1 bit7 (PC2 low phase5) | **R3 / right-stick click** (XInput mode6 byte2 bit `0x80`) |
  | ID14 | key1 bit19 (PB9 low phase3) | **Back / View / Share** (mode6 byte2 bit `0x20`) |
  | ID15 | key1 bit20 (PC7 low phase3) | **Start / Menu / Options** (mode6 byte2 bit `0x10`) |
  | ID16 | key1 bit21 (PC7 low phase1) | extra button, no standard XInput slot — physical label open |
  | ID17 | key1 bit8 (PC0 low phase5) | extra remappable slot k=16 in `0x1e0aaaa` |
  | ID18 | key1 bit10 (PR1 low phase5) | extra remappable slot k=18 |
  | ID31 | key1 bit9 (PB9 low phase5) | extra remappable slot k=17 |
  | ID32 | key1 bit11 (PC7 low phase5) | extra remappable slot k=19 |
  | M key | key1 bit22 (`0x400000`, PC7 low phase4) | **M / function key**, not a logical ID |
  - Extra remappable profile slots `P_k = profile+0x40+7k` (k=16..19,
    `0x1e0aaaa`) are assigned IDs **17, 31, 18, 32** in that order (skipped
    when `b[S+0x1a7c] != 0`); no L4/R4/L5/R5/paddle strings exist in the
    image. ID14=Share/Back and ID15=Options/Start are inferred with high
    confidence from the mode6 report bit positions.
  - **M key combos** (boot-RAM `0x1e57d90..0x1e57fc0`): tests
    `key1 & changed` masks `0x400001/2/4/8` (M + d-pad up/down/left/right)
    and logs `"M Up Press!"` (`0x1e28068`), `"M Down Press!"` (`0x1e282ad`),
    `"M Left Press!"` (`0x1e282bc`), `"M Right Press!"` (`0x1e28466`),
    adjusting `XboxOneSpeakerVol`, `Speaker_Volume`, `ChatBackGroudPercent`.
    `"FunkeyIn++++=0x%x"` (`0x1e28c28`) logs the key1 dword at `0x1e0c214`;
    `"set l2 quick!"`/`"set r2 quick!"` (`0x1e28361`/`0x1e28370`, refs
    `0x1e57be6/0x1e57c12`) are quick-trigger toggles (likely M combos).
  - **Key2 `[S+0x5e4]`** (cleared each scan at `0x1e08d14`; written at
    `0x1e091cc..0x1e091e4` from PA11 high = bit0, PA2 high = bit1) is **not**
    in logical ID tables or remap descriptors. Its only readers are
    `0x1e59f4e` and `0x1e5a0cc` in the `b[141]==7` report/telemetry tail:
    `(key2<<5)` sets report flag bits `0x20`/`0x40` in `b[S+6494]` and
    `b[S+2875]`. Physical roles of PA11/PA2 are inferred/open (two direct
    GPIO switches exported only as report flags).

- **Power-on button log/flag handler `0x1e0c37a..0x1e0c454`** (inside
  `0x1e0baa4`; `r11=0xf980`, `r4=0x176`, reads `dword[0xf980+0x5d8]`; all
  strings relative to `r10=0x1e279d0`):
  | key1 bit | test | log string (VA) | flag set in `0xf980+...` |
  |---:|---|---|---|
  | 14 (`0x4000`) | at `0x1e0c382` | `power on Cross press` (`0x1e29675`) | — |
  | 16 (`0x10000`) | `0x1e0c392` | `power on square press` (`0x1e29a11`) | `0x598=1` |
  | 15 (`0x8000`) | `0x1e0c3b0` | `power on Circule press` (`0x1e29ba1`) | `0x59c=1` |
  | 17 (`0x20000`) | `0x1e0c3ce` | `power on Triangle press` (`0x1e29e7d`) | `0x5a0=1` |
  | 18 (`0x40000`) | `0x1e0c3ec` | `power on PS press` (`0x1e28cf9`) | `0x5a4=1` |
  | 19 (`0x80000`) | `0x1e0c408` | `power on Share press` (`0x1e2968b`) | `0x5a8=1` |
  | 20 (`0x100000`) | `0x1e0c424` | `power on Options press` (`0x1e29bb9`) | — |
  After those it calls phase helper(4) (`0x1e0c434`), checks `PORTC.IN & 1`
  (`[r8+0]`) == 0 -> `power on L1 press` (`0x1e28d0c`), then calls
  `0x1e08b76(1)` (PR1) and if 0 (low) -> `power on R1 press` (`0x1e28d1f`).
  Note `L1`/`R1` use PC0 low / PR1 low in phase 4, matching key1 bit4 = PC0
  low and bit5 = PR1 low; the rest of the bits are not named here yet.

- **Debounce / edge tracker: `0x1e16e18`** (called from `joypadtask` right
  after trigger processing at `0x1e19200`; state fields at `0xf980`):
  - `b[0xf980+0x98]` = debounce timer (10 ticks); `dword[0xf980+0x5d4]`
    (index 373) = changed/edge bits; `dword[0xf980+0x5d8]` (index 374) = key1
    current; `dword[0xf980+0x5dc]` (index 375) = previous accepted key1;
    `dword[0xf980+0x5e0]` (index 376) = previous accepted sample used for XOR.
  - Each call: if timer != 0, decrement it (`r4 = timer-1`); always clear
    `[0xf980+0x5d4]`. If `key1 != [0xf980+0x5dc]`: accept new key1 into
    `0x5dc`, set timer=10, leave edge bits cleared.
  - Else if timer expired (`r4 == 0`): set timer=10; `changed = key1 ^
    [0xf980+0x5e0]`; store `changed` to `0x5d4`; update `0x5e0 = key1`.
    If `(changed & 0x80080) == 0x80080` and `(key1 & 0x80080) == 0x80080`
    (bits 7 and 19 newly pressed together), set
    `b[0xf980+0x2d] = (b[0xf980+0x20d] == 0)`.
  - Bit14 (`0x4000`) level/edge flags (resolved stale note: `22 ea 80 ec` is
    `if ((r2 & 0x4000) == 0)`, see §1): `b[0xf980+0x25fe]` = key1 bit14
    level (set when bit14=1, cleared together with `0x25ff` when bit14=0);
    `b[0xf980+0x25ff]` = sticky bit14 newly-pressed edge, set when
    `(changed & key1 & 0x4000) != 0` (`r1 &= r2` at `0x1e16eaa`) and cleared
    only when bit14 is released.

- **Logical key query `0x1e1b7e4(descriptor, out_ptr)`** (huge function
  `0x1e1b7e4..0x1e1d170`, no direct call xref found yet — likely indirect
  callback/function pointer; `pi32fw funcs` misses it):
  - Gating: returns early (no output written) when
    `b[0xf980+0x900] == 2` **and** `b[0xf980+0x58c] & 1 == 1`
    (`0x1e1b7ee..0x1e1b802`; Ghidra: `if (cRam00010280==2 &&
    (((bRam0000ff0c^1)&1)==0)) return;`).
  - `descriptor[0]` type: `1` = raw key state (uses `tbh` table
    `0x1e1b82c`), `2` = pressed-edge state (uses table `0x1e1b890`,
    tests `key1 & changed`), `3` = constant 1, other = 0.
  - `descriptor[1]` = logical key ID 1..32 (`id-1` indexes the table; entry
    `e` at table base gives target `table_base + 2*e`). IDs 21..30 map to
    the shared invalid/zero case.
  - **Table 1 (raw, `0x1e1b82c`)**: IDs 1..7 = key1 bits 0..6; ID8 =
    bit7 (`b[0x5d8] >> 7`); ID9 = bit14; ID10 = bit15; ID11 = bit16;
    ID12 = bit17; ID13 = bit18; ID14 = bit19; ID15 = bit20; ID16 = bit21;
    ID17 = bit8; ID18 = bit10; ID19 = bit12 OR bit29; ID20 = bit13 OR
    bit30; ID31 = bit9; ID32 = bit11.
  - **Table 2 (edge, `0x1e1b890`)**: same ID→bit map, but tests
    `key1 & changed` (newly pressed this debounce window); IDs 1..7 bits
    0..6, ID8 bit7, IDs 9..16 bits 14..21, ID17 bit8, ID18 bit10,
    ID19 bit12 OR bit29, ID20 bit13 OR bit30, ID31 bit9, ID32 bit11.
  - IDs 19/20 confirm trigger full-press = virtual trigger curve bit
    (12/13) OR hardware end-stop bit 29 (PR1 low phase 1) / 30 (PB9 low
    phase 1).
  - Result byte written to `*out_ptr` at `0x1e1bc3e`; then if
    `b[0xf980+0x6a0] != 0` execution continues into the remap/action part
    at `0x1e1bc4c..` (not yet decoded; see §6).

- **Keyscan task `0x1e1e846` / `keyschk` `0x1e1e8d6` (resolved)**:
  - Message loop `0x1e1e868` waits on `0x0200b132` (`r0==13`), dispatches
    `0x4000c8` (init `0x1e1e87c`) and `0x4000ca` (tick `0x1e1e8a6`).
  - Init: `0x1e0ba40(0xf980+0x998, 30, 8)`, `0x1e0ba40(0xf980+0x98c, 4, 8)`
    (timed sampler structs), `0x1e0932a(base 0x15710, 2048)` -> handle at
    `[S+462*4]` (1848); lazy `0x200` buffer via `0x1e12f16`.
  - Tick `0x4000ca`: decrements `b[S+0xa1]` if nonzero, then calls
    **`0x1e57208`** (per-tick input/profile/report processor), which calls
    the hardware scan `0x1e08d00` at `0x1e5729a` (per-tick order:
    `0x1e08d00`, `0x1e16d6c`, `0x1e16e18`, `0x1e131e4`, `0x1e13462`,
    `0x1e16ebc`, `0x1e142c4`; matches `0x1e191de` in joypadtask).
  - `keyschk` `0x1e1e8d6` (called from boot-RAM IRQ `0x1e53c2c..c3a` when
    `b[S+188]==1`): returns if `b[S+0x584]==0` or `b[S+0x56c]!=0` or
    `b[S+0xa1]!=0`; posts `0x4000ca` to `keyscantask` (`0x1e27f5c`) via
    `0x1e5c9ec`; on success increments `b[S+0xa1]` and calls
    `0x1e0fc5c(S+0x98c, S+0xcec, S+0xab8)` (periodic ring sampler pushing
    ADC slot0 into `S+0xcec`; consumer inferred telemetry/charging).
  - `b[S+0x584]` set at `0x1e0e01c`; `b[S+0x56c]` toggled in event handler
    `0x1e0e7ce` (`0x1e0e7de`/`0x1e0e8f0`).
- **Profile hotkey combos** (boot-RAM `0x1e589ac..0x1e58af2`, on accepted
  key1 `[S+0x5e0]`): bit22 (M key) + face button:
  | mask | combo | profile |
  |---|---|---|
  | `0x420000` | M + Triangle (bit22+bit17) | 1 |
  | `0x408000` | M + Circle (bit22+bit15) | 2 |
  | `0x404000` | M + Cross (bit22+bit14) | 3 |
  | `0x410000` | M + Square (bit22+bit16) | 4 |
  On change (`b[S+0xfa22] != N`): `b[S+0x678]=1`,
  `b[S+0xfa22]=b[S+0xfa23]=N`; if `b[S+0x1fed]==0 && b[S+0x85]!=0 &&
  b[S+0x90]!=2` calls `0x1e0254e(1)`; `[S+0x11a00] |= 0x20000`; tail
  `0x1e58af2`: `b[S+0xf9fb]=N`, call `0x1e19f4c`, action save via
  `0x1e0041c(1,0x1600,&b[S+0xfa22],1,0)`, zero 132 B remap array `S+0x11604`.
  `0x1e0254e(1)` logs `"Exit App Enter Xinput"` (`0x1e257e0`) and resets
  USB modes per flags (see §4.9).
- **Other joypadtask long-press combos** (run when `b[141]==6`; timers
  `h[S+374]`/`h[S+376]` tick counts; thresholds 3001/4001 ~ not wall-clock
  calibrated; log base `r14=0x1e279d0`):
  | mask | held buttons (key1 bits) | action/log |
  |---|---|---|
  | `0x640000` | 22,21,18 (M + ID16 + Home) | `0x1e016ec`/`0x1e024e4(1)` mode reset (`0x1e1834c`) |
  | `0x540000` | 22,20,18 (M + Options + Home) | `"Set Auto Check Usb Mode!"` `0x1e2a178`; mode switch/save (`0x1e183a8`/`0x1e18d0c`) |
  | `0x340000` | 21,20,18 (ID16 + Options + Home) | `"Xinput Xbox Mode Change!"` `0x1e2a15e` / `"xinputhid Xbox Mode Change!"` `0x1e2ab99` / `"wire change xinputhid mode!"` `0x1e2ab7c`; action struct `S+0x898` |
  | `0x1C0000` | 20,19,18 (Options+Share+Home) | housekeeping (`0x1e184fc`) |
  | `0x580000` | 22,19,18 (M + Share + Home) | housekeeping (`0x1e1860e`) |
  | `0x300000` | 21,20 (ID16 + Options) | `"android Xbox Mode Change!"` `0x1e2a619` (`0x1e18510`) |
  | `0x90000` | 19,16 (Share + Square) | `"xinputhid Xinput Mode Change!"` `0x1e2afaa` (`0x1e1857c`/`0x1e18c22`) |
- **Boot combos** (`0x1e0c190..0x1e0c1ee`, `b[0x146]==6 && b[0x158]!=1`,
  loop <=50): `(key1 & 0x140000)==0x140000` (bits 20+18, Options+PS) and
  `0x1e05fe0()!=0` -> after 50 loops log `"user enter usb updata mode\n"`
  (`0x1e2a763`), `0x1e09286`, `0x1e52b20`, hang. Else
  `(key1 & 5)==5` (bits 0+2, d-pad up+left) -> `b[0x580]=1`, `b[0x638]=1`,
  `b[0x58c]=0`, call `0x1e0488c` (dinput test PID5437).
- **Power-on 24G combo** (`0x1e0c46e..0x1e0c498`): flags `b[S+0x5a4]` (PS),
  `b[S+0x59c]` (Circle), `b[S+0x598]` (Square), `b[S+0x5a0]` (Triangle) all
  set -> logs `"Enter 24G Carrier Output Mode\n"` (`0x1e2aef0`), sets
  `b[S+0x2e4]=1`. Timer `0x1e481fe(callback 0x020036e8/VA 0x1e557ac,
  period=2)` increments 24 dwords `S+6876..+96`. `b[0x2e4]` drives 24G
  carrier state machine `0x1e16006` (`tbb`, `h[S+352]>=200` advances
  `h[S+354]` 0..3) and 24G sleep path `0x1e177fe`/`0x1e17a80` (key1 bit7
  or `dword[S+0x4bc] >= 30001/120001` -> `0x1e0b5c8(14)`, logs
  `"24G Carrier Mode enter sleep\n"` `0x1e2ae3c`).
- Also `[JOYPADTASK]` logs at `0x1e2cc67` (`wire pc set:USB_PC`) and
  `0x1e2d437` (`wire xbox set:USB_XBOX`).

### 4.3 Sticks (hjc723 external chip / processing)

- **Correction / live results (2026-12-21, notes/14-sticks.md):**
  - PA6 ("pedestal power") powers the stick chip.
  - The wire rate is 500000 (BAUD div 23 @ 48 MHz).
  - The UART2 registers are 32-bit spaced (BAUD +8, OTCNT +0x10, RXSADR +0x1C, RXEADR +0x20, RXCNT +0x24, HRXCNT +0x28), not br23.h's packed layout.
  - Raw LY falls pushing up and raw RX falls pushing right.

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
- **Resolved (§4.1.1):** UART2 with RX **PA3** (`IO_PORTA_03`), TX unused;
  requested 470,588 baud (wire ≈500 kbaud); 4-byte frames
  `[ID,val_hi,val_lo,CRC8 poly 0x31 init 0]` with IDs `0xAA=LX, 0x55=LY,
  0xCC=RX, 0x33=RY`, parsed by boot-RAM ISR `0x1e56846` into
  `h[0xf980+0xb6f..0xb72]`; LY/RX inverted in the scan (`0x1e08d62`/`0x1e08e52`).
  Hardware confirmation of the chip/protocol still pending (no PCB check yet).

### 4.4 ADC / triggers / battery / hall inputs

- **Resolved (§4.1.1):** channel table `0x1e2ee1c` slots 0..6 = ch6 **PB3**,
  ch9 **PB10**, chA **PC4**, ch3 **PA10**, ch4 **PA12**, chF mux,
  `0x50000F` **VBAT**; **PA6** pedestal power enable (active high, `0x1e0827c`
  / close `0x1e145cc`); **PA8** dock/charge input (`0x1e14500`); ADC IRQ
  `0x1e53a90` (RAM `0x19cc`) stores `h[0xf980+0x28e]` and slot copies
  `h[0xf980+0xab8+2*slot]`; boot VBG/VBAT reads at `0x1e48d18..0x1e48f88`.

- **ADC read helper**: `0x1e08158` takes channel in `r0`, writes
  `JL_ADC->CON` (`0x1e3100`) with channel bits `<<8 | 0x6e`, sets bits
  `0x10|0x40`. `0x1e08130`/`0x1e0814c` are interrupt/control helpers.
- **ADC scan IRQ handler**: boot-RAM listing **`0x1e53a90`** (runtime RAM
  offset `0x19cc`), `push {psr,rets,reti}`, reads `JL_ADC->RES` (`+4`), stores
  it into the `0xf980` state area, then starts next conversion via
  `0x01c5a21c` (wrap-aware call) with channels seen: `0x9`, `0x6`, `0xf`,
  `0x50000f`. Logs `power scan adc over!!` (`0x1e29a3f`, ref `0x1e53b3a`) and
  `vbg adc value err!!!!!` (`0x1e29cf2`, ref `0x1e53b52`).
  - **Slot storage decoded** (`0x1e53aa0..0x1e53b0a`): every conversion stores
    the raw result at `h[0xf980+0x28e]` (index 327), then copies it to
    `h[0xf980+0xab8 + slot*2]` where `slot = dword[0xf980+0x730]`; a flag
    `b[0xf980+0x72c]`/`[+0x730+0x34]` and slot cursor (`[+0x730]`, wraps over
    0..6) advance the scan. `h[0xf980+0xab8]` and `h[0xf980+0xaba]` are
    therefore **ADC slot 0 and slot 1 raw samples** (used as trigger 1/2).
- Init/read sites: `0x1e0c0fc..0x1e0c14a` ("adc scan not over!!" `0x1e25b68`
  ref `0x1e0824a`, `0x1e082aa`), and app_core init VBG/VBAT reads
  `0x1e48d2c..0x1e48f4e` (`adc_read` calls at `0x1e48d32`, `0x1e48e22`,
  `0x1e48e42`, `0x1e48f02`, `0x1e48f4e`).
- Analog/no-pull pins observed in §4.1: **PB3, PB10, PA12, PA10, PC4**. On
  the C2 (same shared GameSir codebase) PB3/PB10 are the hall triggers
  (AD_CH_PB3=6, AD_CH_PB10=9); here the same two channel numbers appear in the
  scan IRQ, so **likely G7 Pro hall triggers are PB3/PB10**, but this is
  inferred, not yet proven by report-path tracing. The trigger slot mapping
  below ties slot 0/1 to the trigger fields.
- **Trigger ADC processing `0x1e16d6c` (decoded; called from `joypadtask` at
  `0x1e191fc`)**:
  - Gets current profile config via `0x1e02168` into `r4`. It reads
    `b[0xf980+0xa2]`, subtracts 1, and if the result is `<= 4` indexes the
    dword table at `0x1e26fb0`; otherwise the `sxtb` low byte of
    `0x3050 + 0x136c0 = 0x16710` gives index `16` (`0x10`). The table holds
    small RAM addresses, not XIP pointers: entries 0..4 =
    `0x16710, 0x168f0, 0x16ad0, 0x16cb0, 0x16e90`; entries 8..19 =
    `0x11460, 0x11464, 0x11468, 0x1146c, 0x11470, 0x11474, 0x11478,
    0x11494, 0x11498, 0x1149c, 0x114a4, 0x114ac` (default index 16 ->
    `0x11498`).
  - raw1 = `h[0xf980+0xab8]`, raw2 = `h[0xf980+0xaba]` (ADC slots 0/1 = ch6
    PB3 / ch9 PB10); each is transformed as
    `((raw << 2) ^ 0xffc) & 0xffff` (12-bit inverted hall value).
  - **Filter `0x1e167b4(state, value)`**: states `0xf980+0xffe` (trig1) and
    `0xf980+0xfc0` (trig2), 62-byte structs (memset to 0 then
    `h[state+28]=16`, `h[state+30]=512`, config words at `state+32..`).
    Core path confirmed: shifts 8-halfword history down (`state+46..60`,
    newest at `+46`), `sum >> 3` average, warm-up counter
    `b[state+43]`/ready flag `b[state+42]` (returns 0 for the first 8 calls),
    updates stored filtered value `h[state+44]` only when
    `abs(new_avg - stored) > 3` (`0x1e198a2` = abs difference). Remaining
    adaptive slew/hold math uses soft-float helpers and fields
    `state+0/+2/+4/+6/+8/+12..+30` (`h[+28]=16`, `h[+30]=512`) — not fully
    decoded; clean-room firmware initially uses warm-up + 8-sample average.
  - Stores filtered raw: trigger 1 at `h[0xf980+0x1a2]`, trigger 2 at
    `h[0xf980+0x1a4]`.
  - **Curve/calibration `0x1e16b6e(cfg_ptr, val)`** — called with
    `cfg+0xcc` (trigger 1) and `cfg+0xe8` (trigger 2), 28-byte descriptor:
    - `+2` enable; if `==1` and `b[+4] > b[+3]`: `start=b[3]*1023/100`,
      `end=b[4]*1023/100`; `val<=start` -> 0; else `q=(val-start)*1023/
      (end-start)` (stock keeps q when `q & 0xfc00 <= 0x3ff`, otherwise
      falls through to the `end==start` test; clean-room clamps 0..1023).
      If `end==start`: `val!=0` -> 1023 else 0; if `end<start` value
      unchanged.
    - If signed `b[+12] >= 0 && b[+15] == 1` and scaled value != 0: 5-node
      piecewise curve using byte pairs `b[+18..+27]` (node i:
      `X[i]=x_i*1023/255`, `Y[i]=y_i*1023/255`);
      `val<Y[0]`: `X0!=0 ? val*Y0/X0 : val`; for segments
      `(Y0,X1)`, `(X1,X2)`, `(X2,X3)`, `(X3,X4)`: linear interpolation with
      signed quotient `Y_i + (val-X_i)*(Y_{i+1}-Y_i)/(X_{i+1}-X_i)` when
      `X_{i+1}>X_i` and `Y_{i+1}>Y_i`, else input value; beyond `X4`:
      `Y4==255`-node -> 1023, `X4==1023` -> Y4, else extrapolate linearly
      from `(X4,Y4)` to `(1023,1023)`.
    - If `b[+2]==1`: percent remap `lo=b[+5]`, `hi=b[+6]`:
      `hi>lo`: `loS=lo*1023/100`, `hiS=hi*1023/100`,
      `out=loS+(hiS-loS)*v/1023` (0 if v==0; clamp to hiS);
      `hi==lo && v!=0` -> `hiS`; `hi<lo` unchanged.
    - Returns r4 (0..1023).
  - Curve output stored at `h[0xf980+0x18c]` (trigger 1) and
    `h[0xf980+0x18e]` (trigger 2). If output != 0, ORs key1 virtual bit
    **12** (`0x1000`) / **13** (`0x2000`) into `dword[0xf980+0x5d8]`
    (`0x1e16dba` / `0x1e16de4`). `0x1e16d6c` never clears bits 12/13; the
    scan prologue `0x1e08d00` clears key1/key2 each call (`0x1e08d02..d14`),
    so bits 12/13 are **level-per-scan** and flow into the normal debounce
    tracker (`changed`/logical IDs 19/20).
  - Range/end-stop tracking: if filtered raw1 >= 13 clears
    `b[0xf980+0x5e8]`; if filtered raw2 >= 13 clears `b[0xf980+0x5ec]`;
    increments `b[0xf980+0x9a]`. Scanner initializes both flags to 1
    (`0x1e08d18/d22`); hardware end-stop bits 29/30 also clear them.
  - **Boot-RAM end-stop override** (`0x1e57d3a..0x1e57d78`): key1 bit29 ->
    `key1 |= 0x1000`, `h[S+0x18c]=1023`, `b[S+0x5f8]=1`; bit30 ->
    `key1 |= 0x2000`, `h[S+0x18e]=1023`, `b[S+0x5fc]=1`. Calibration monitor
    `0x1e57710..0x1e577e4`: value `<=19` sets `b[S+0x2137/2138]=1`,
    `>=1001` sets `=3`.
  - **Consumers of `h[S+0x18c]/[0x18e]`**: report builder `0x1e1d7a6`
    (`0x1e1d85c`/`0x1e1d884`): bit12 -> `b[S+5060]=h[0x18c]*255/1023`,
    `b[S+5058] |= 4`; bit13 -> `b[S+5061]`, flags `|= 8`. PID5437 path
    `0x1e5afae/0x1e5afd6` (flags `b[S+4994]`); telemetry
    `0x1e59e00/0x1e59e04`; boot-RAM `0x1e587e6/f6` copies to
    `h[S+0x1bb4]/[0x1bb6]` on changed bits 12/13.
  - **Correction:** `0x1e17810`/`0x1e17a92` are **not** trigger calibration.
    They test key1 bit7 (ID8) and compare `dword[S+0x4bc]` (index 303) vs
    30001/120001, logging `"24G Carrier Mode enter sleep"` (`0x1e2ae3c`) —
    part of the 24G state machine, not triggers.
- **Correction (2026-12-21, notes/13):** `0x1e16ebc` is the rumble/trigger-motor state machine, not trigger calibration; the filter `0x1e167b4` holds the calibration (rest `h[T+4]`, full `h[T+6]`, EEPROM 0x1740/0x1760) and a square-root 5-segment linearisation, and the hair-trigger engine is `0x1e11c3c`. Full decode in `notes/13-hall-triggers.md`.
- **(superseded) Trigger zero/calibration state machine `0x1e16ebc`** (called at
  `0x1e1920c`; wrappers `0x1e1720c`/`0x1e1726e`/`0x1e172cc`): first calls
  `0x1e133dc`, `0x1e1343c`, `0x1e1349c`, `0x1e134e6`; has 4 sub-states keyed
  by `b[0xf980+204..207]`, outputs `h[0xf980+248/250/252/254]`, raw inputs
  `h[313/314]`, `h[309/310]`, `h[321/322]`, `h[317/318]`, and thresholds in
  config at `0xf980+606/608/612/614`. Gated by `b[0xf980+3220]`;
  `0x1e16ece` initializes the threshold table `h[0xf980+614..]` (7000, 100,
  9500, 9500, 4000, 100, 3500, 8000, ...) — exact semantics still open.
- `adc_sr:%d,%d` string at `0x1e28104` referenced at `0x1e4eac0` (RTC/audio
  or other ADC path; inspect if needed).

### 4.5 IMU (qmi8658 / lsm6ds) and I2C/auth

- Strings: `qmi8658 err!` (`0x1e281e3`, ref `0x1e0a81e`), `lsm6ds3 err!`
  (`0x1e281d5`, ref `0x1e0a82e`), `lsm6dsvd err!` (`0x1e2837f`, ref
  `0x1e0a834`), `bmi423 chip_id = 0x%x`, `scs3308tr chip_id = 0x%x`,
  `bmi423 ok!`, `scs3308tr ok!` (shared IMU support list).
- **I2C bus init (resolved, §4.1.1)**: function `0x1e07ffa` (labels
  `iic_isr_init\n` at `0x1e080e8`) configures **SCL PB4, SDA PB6** via IOMAP
  `CON1` group 2, `JL_IIC` (`0x1e2400`) at 480 kHz, IRQ22 prio3 handler
  `0x1e096c6`, flags `b[0xf980+0x52c]/+0x530`. EEPROM is a 24C64 at
  `0xa0/0xa1` (`0x1e09808` read, `0x1e0a8b8` write), sensor record at EEPROM
  `0x1840` len 3 `{sensor_id<=0xc,0x6a,0xa6}` checked at `0x1e0c884..0x1e0c94c`.
- I2C transactions: `0x1e093ae`, `0x1e094ca`, `0x1e095d4`, `0x1e09808`,
  `0x1e09af6` etc; timeout logs `hw iic read sensor over time` (`0x1e25a4f`,
  ref `0x1e09abc`) and `hw iic write sensor over time` (`0x1e25a30`, ref
  `0x1e09b9a`).
- `hw_i2c_task` entry `0x1e1299a` (created at `0x1e0dfec`) runs the polling
  loop, calling `0x01e11eba`; also uses event codes `0x40012c`/`0x40012d`.
- **Sensor probe/init (resolved, §4.1.1)**: dispatcher `0x1e0a046(id)` with
  table `0x1e0a06e` covers IDs `0..12` (QMI8658 0xd4, LSM6DS3TR/LSM6DSVD
  0xd6, ICM42607C 0xd2, LSM6DSOETR3 0xd6, BMI160/BMI120/ICM42670L/SCS3308TR/
  BMI325/BMI423/BMI323). Which chip is physically populated on the G7 Pro is
  still unmeasured (likely QMI8658).
- **SCC / PS auth chip path**: I²C address `0x40` write / `0x41` read,
  CRC16 table `0x1e262c8`, routines `0x1e095d4/0x1e09666/0x1e096d0`
  (`scc_read_timeout` `0x1e25a83`, `scc_0xffffffff` `0x1e28253`, `scc_cmd_load`,
  `SCC_Data_Proc`, `SLS52OneWayAuthTestReady`); `0x1e09566` in this cluster is
  a soft-reset helper. Note as lead/open question whether G7 Pro populates the
  auth chip.

### 4.6 Rumble motors / MCPWM

- **Resolved (see §4.1.1):** `JL_MCPWM=0x1e3000`; init `0x1e07f16` ("motro
  init" `0x1e25c12`) configures ch0/timer0 **PA0 100 Hz**, ch1/timer1
  **PB0 18 kHz**, ch2/timer2 **PB7 140 Hz**, ch4/timer4 **PA9 18 kHz**.
  Duty helper `0x1e07ad2` computes `cmpl/ch = tmr_pr*duty/10000` and caches at
  `0xf980+0x9bc+2*ch`; wrappers `0x1e07a52/0x1e07a92/0x1e07b46/0x1e07b68`,
  `0x1e13a9a`; profile intensity bytes `[ptr+0x200..0x203]` map to channels at
  `0x1e16ebc` (ch2←0xf8, ch0←0xfa, ch1←0xfc, ch4←0xfe).
- `0x1e07b88`: modified MCPWM init (logs `[MCPWM] mcpwm clk`, `pwm_ch`,
  `tmr`, `con0`, `MCPWM_CON0`, `pwm ch%d_con0/con1`; strings
  `0x1e29ab2..0x1e2de3a`). `0x1e07946` is a SPI/timebase helper used by the
  RGB LED path, not MCPWM.
- Close paths: **`0x1e0acf0`** and **`0x1e0ad08`** (`close motor pwm` at
  `0x1e0ad20`, string `0x1e25c1e`); sleep teardown `0x1e0b4d8` logs
  `motro port close` (`0x1e28b24`) and calls `0x1e0acd8`/`0x1e0ad08`.

### 4.7 LEDs (SPI RGB + PWM LED controller)

- **Resolved (see §4.1.1):** RGB LED chain is on **SPI1** with **PC5 MOSI,
  PC4 CLK, PC3 MISO**, 6.7 MHz. `0x1e07a00` stages the 27-byte table at
  `0xf980+0xf2e4`, expands each byte MSB-first to 8 SPI bytes (`0xC0/0xFC`)
  into the 216-byte buffer `0xf980+0x2520`, zeroes `0xf980+0x25f8/25f9`, then
  calls `0x1e079cc(len=218)`. `0x1e079cc` sets busy `b[0xf980+0x524]=1`,
  configures SPI1 `CON=0x1e1d00` with address `0xf980+0x2520`, and calls
  boot-RAM helpers `0x1e535e0/0x1e535fc`. Pins come from IOMAP `CON1`
  `0x1e511c` bit4 plus row `0x1e2da77` (`{PC3,PC5,PC4}`). IRQ15 prio3 handler
  `0x1e11c14`; `0x1e07a3e` clears the RGB table.
- `rgb spi_isr_init` (`0x1e28a28`, ref `0x1e0be14`) and
  `rgb led spi init over` (`0x1e298e6`, ref `0x1e0be30`); `0x1e0be1c` calls
  `0x01e479b4` with `r0=0xf, r1=3, r2=0x1e11c14` (IRQ registration).
  `0x1e11bf0` computes a 3-byte CRC/XOR table (`0x1e26a58`) for LED framing.
- Host-app LED commands: `rev rgb data!` (`0x1e257f7`, ref `0x1e00cfe`) and
  `set rgb ctrl %d %d` (`0x1e29090`, ref `0x1e02d80`).
- **PLED** path in app_core init (`0x1e491ca..0x1e49242`): clears
  `JL_PLED` (`0x1e5200`) CON0..CON3, sets `CON3 |= 0x10` then `0x40` (`0x50`), P33 reg `0xa6=2`,
  `b[0xf980+0xadc+14]=4`, logs `[PWM_LED] clock = ...`, configures **PA5**
  output high (`0x1e4922c..`), state `+13=5/+15=1/+12=1`, callback
  `[+16]=0x1e279d0+0x1f8`; `PWM_LED` logs at `0x1e2e628`. `0x1e0ad80` is PMU
  LDO15 init, not PLED.
- **Resolved 2026-12-22 (notes/17):** the SPI1 chain is the 4-pixel Xbox-button
  ring (0 TL, 1 TR, 2 BL, 3 BR), white on the "G" byte and amber on the "R" byte
  (not RGB). PLED/PA5 drives nothing visible.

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
- **VM/syscfg dispatch details (vendor-verified)**:
  - `0x1e4933e` (read) / `0x1e492b0` (write) share predicate/read/write
    helpers `0x1e49314`: entry `[+4]` predicate, `[+8]` read, `[+12]` write;
    special item `0x66` validates a 6-byte MAC against RAM `0xe220+0x20`
    (nonzero, stored checksum `h[0xe246]`, CRC `0x1e018ee`).
  - Dispatch entries `0x1e4a5fc..0x1e4a640` stride `0x18`:
    `0x1e4a5fc` SDFILE cfg_tool (`{0x66,6},{0x6e,6}` list at `0x1e27f20`,
    init/pred/read/write `0x1e49504/0x1e495bc/0x1e495d4/0x1e49624`);
    `0x1e4a614` VM (IDs **1..127**, init/pred/read/write
    `0x1e1ff1c/0x1e20198/0x1e201ec/0x1e20520`, fast path `1..99`);
    `0x1e4a62c` read-only SDFILE `btif`/`cfg_tool` descriptor reader
    (`0x1e49716/0x1e497e0/0x1e49912`, descriptor table `0x1e2711c`,
    always-true predicate). IDs `512..700` route to the descriptor backend;
    writes `0x5c` (8 B) and `0x5d` (20 B) go to VM.
  - **VM partition record format (verified against backup)**: flash
    `0xfc000..0xfdfff` (8 KiB), magic `55 aa aa 55` at `0xfc000`, records
    from `+4`; each = 4-byte header `{crc8, v[3]}` + payload:
    `crc8 = crc16_ccitt(payload, poly 0x1021) & 0xff`,
    `v = b1|b2<<8|b3<<16`, `id = v & 0xfff`, `len = (v>>12)&0xfff`.
    All 11 records (101 bytes) CRC-verify; latest per ID: `6 =
    55 aa 00 56 00`, `7 = 55 aa 78`, `8 = 55 aa 78`, `9 = 00`,
    `0x5c = 30 fc 2e fc c0 0a 01 00`,
    `0x5d = 76 fa fa ff fc ff 78 00 78 00 fc ff 02 00 29 00 7e 00 fd ff`;
    earlier records include `7 = 55 aa 56`, `8 = 55 aa 57`, `9 = 5b`.
    IDs 6/7/8/9 are joystick/calibration state (inferred).
- **1 MiB NOR flash layout (verified against full backup + JLFS header)**:
  - JLFS running header at `0x10000` (`EOFFSET=16`, `"2.55"`, PID
    `JS_3103_DV`, 2 app slots); `0x0..0xfff`, `0x1000..0x1fff`,
    `0x10000..0x10fff` hold byte-identical triple UBOOT headers;
    `uboot.boot` at `0x100c0` (3748 B), `isd_config.ini` at `0x10f64`
    (113 B).
  - `0x11000..0x77b5b`: inactive slot A (directory head zeroed).
  - Active **slot B**: directory header `0x86000` (32 B, ENC key `0xFFFF`,
    all-`0xFF` name; `dcrc=crc16(plain stream)=0x99bf`,
    `off=crc16(encrypted stream)=0xbdef`, `size=0x68797`); SFC-encrypted
    stream (chip key `0x4317`, stream starts at `0x86020`, length
    `0x68797` = `0x86020..0xee7b6`) begins with `app_area_head` at
    `0x86020` (`off=0x1e000c0`, `size=0x5fe48`, `flags=0x83`, `idx=0`,
    `dcrc=0xb710` over plain `[32:0x5fe48]`), subentry headers
    `0x86040..0x860df` (`app.bin`, `cfg_tool.bin`, `VM`, `PRCT`, `BTIF`;
    inline offsets relative to `0x86020`, VM/PRCT/BTIF absolute flash
    addresses); `app.bin` `0x860e0..0xe5ae3` (size `0x5fa04`, dcrc
    `0xe60c`); `cfg_tool.bin` `0xe5ae4..0xe5e67` (900 B, dcrc `0x823a`);
    chained `tone` **area** head at `0xe5e68` (`flags=0x83`,
    `size=0x8770`, dcrc `0xd526` over `[32:size]`, ends `0xee5d8`), 27
    subentry headers `0xe5e88..0xe61e7` (`index.idx` + 26 `.wtg`, offsets
    relative to `0xe5e68`); then chained inline `eq_cfg_hw.bin` at
    `0xee5d8` (`flags=0x82`, `idx=1`, `off=0x20`, size field `0x1df`,
    447 stored bytes at `0xee5f8`, dcrc `0x24c`), ending the SFC stream
    at `0xee7b7` (exclusive).
  - `0xfc000..0xfdfff` VM (8 KiB, first 101 B used);
    `0xfe000..0xfefff` BTIF (4 KiB, 20 B non-FF);
    `0xff000..0xfffff` `key_mac` reservation (all `0xff`); gaps
    `0x77b5c..0x85fff`, `0xee7b7..0xfbfff` are `0xff`.
  - Preserve during custom-flash writes: triple UBOOT headers, active
    header/uboot/config, slot B directory headers, VM/BTIF/key_mac.
    Packaged `00_flash.bin` (432,128 B, `EOFFSET=1`) is a compact factory
    image, not the live 1 MiB layout.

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
- **USB report descriptor selection `0x1e038a2`** (GET_DESCRIPTOR bRequest 6,
  wValue high `0x22`; standard/HID request handler `0x1e037ce`, registered by
  `0x1e03624`/`0x1e0364a` into interface struct tables at
  `[b[0xf980+487<<2]]+548/+568`):
  - Special case: `b[0xf980+712]` (`0xfc48`) != 0 and `wIndex` low ==
    `b[0xf980]` → source VA `0x1e2fe95` (file `0x2fdd5`), length **214**
    (composite keyboard RID3 + consumer RID2 + mouse RID9 + vendor `0xFFF0`
    IDs `0x10/0x12` in, `0x0F` out). Set up by interface-1 builder `0x1e0524a`
    (which also sets `b[0xf980+0]=iface#`, `b[0xf980+0x2c8]=1`).
  - Else length from **`0x1e0366c`**: priority `0x580`→177, `0x588`→105,
    `0x41c`→166, `0x420`→283, else 78.
  - Source selection on the same flags:
    - `0x580` → VA `0x1e2fd32` (file `0x2fc72`), **177 B** axes-first gamepad
      RID1 + vendor page `0xFFF0` `0x10/0x12/0x0F`.
    - else `0x41c` → VA `0x1e2fc8c` (file `0x2fbcc`), **166 B** buttons-first
      gamepad RID1 + second top-level vendor collection RID `0x43`/`0xA2`.
    - else `0x420` → VA `0x1e30510` (file `0x30450`), **283 B** Xbox-style
      RID1 16-bit axes input + RID2 output.
    - else default → VA `0x1e2f5e1` (file `0x2f521`), **78 B** plain
      17-button/6-axis gamepad with no report ID.
    - Note: there is **no `0x588` source branch** — if `0x588` is set the
      length is 105 but the source falls through to the 78 B default template
      (over-reading 27 B of following rodata). `0x588` is a vendor-class mode
      (see below), so compliant hosts never request type `0x22`.
- **HID/class descriptor handler `0x1e03816`** (GET_DESCRIPTOR type `0x21`):
  - Special `b[0xfc48]!=0` + `wIndex` low == `b[0xf980]` → source VA
    `0x1e2b10a` (file `0x2b04a`), 9-byte HID descriptor copied, length field
    patched to **214**.
  - Else `0x580` → source VA `0x1e2b16a` (file `0x2b0aa`), patched to 177.
  - Else `0x588` → source VA `0x1e2c74d` (file `0x2c68d`), copies 9 bytes,
    patched to 105. **Resolved:** this is not a HID class descriptor at all,
    but the start of a 16-byte vendor blob (`10 21 10 01 01 24 82 14 03 00 03
    13 02 00 03 00`); `0x588` interface 0 is vendor class `0xff/0x5d/0x01`, so
    the generic responder patching wDescriptorLength=105 is a stock quirk.
  - Else `0x41c` → source VA `0x1e2b0ca` (file `0x2b00a`), patched to 166.
  - Else picks `0x420`-config HID desc VA `0x1e2b0ea` (file `0x2b02a`,
    bcdHID `0x1101`) if `0x420` is **zero**, else default-config desc VA
    `0x1e2b18a` (file `0x2b0ca`, bcdHID `0x0111`), then patches bytes +7/+8 to
    the report-descriptor length. The apparent swap (`0x420` nonzero selects
    the default descriptor) is a stock branch quirk; verify with live `lsusb`.
- **Configuration descriptor builder `0x1e052d4`** (GET_DESCRIPTOR type 2):
  - 9-byte header from file `0x27c38` (`09 02 00 00 00 01 00 80 fa`; total
    length/num-interfaces patched at runtime).
  - Interface-0 block from `0x1e036a8`:

    | Flag | File | Len | Class/endpoints |
    |---|---|---|---|
    | `0x588` | `0x2c6ab` | 39 | vendor `ff/5d/01`, 9B iface + 16B blob + IN `0x82` 32B int1 + OUT `0x02` 32B int8 |
    | `0x580` | `0x2b0a1` | 32 | HID, bcdHID `0x0111`, IN `0x82`/OUT `0x02` 64B int1/int5 |
    | `0x58c` | `0x29757` | 23 | vendor `ff/47/d0` Xbox GIP, OUT `0x02` 64B int4, IN `0x82` 64B int2 |
    | `0x41c` | `0x2b001` | 32 | HID bcdHID `0x0110`, IN `0x82`/OUT `0x02` 64B int1/int10 (HID desc wLen static 191, patched to 166) |
    | `0x420` | `0x2b021` | 32 | HID bcdHID `0x1101`, IN `0x82`/OUT `0x02` 64B int5/int5 |
    | default | `0x2b0c1` | 32 | HID bcdHID `0x0111`, IN `0x82`/OUT `0x02` 64B int1/int1 |

    After copy, the copied block's wDescriptorLength (offset 16/17) is patched
    from `0x1e0366c()` only when `0x58c==0` and `0x588` is even (i.e. the HID
    default/`0x41c`/`0x420` blocks); `0x588` and `0x58c` keep their static
    bytes. `0x580` uses its own `0x1e03612` copy path.
  - Interface-1 block from `0x1e0524a` when composite: file `0x2b041`, len 32
    (iface 1 alt0 class 3 HID, bcdHID `0x0110`, wLen patched to 214, IN `0x84`
    64B int1, OUT `0x04` 64B int5); sets `b[0xf980+0]=iface#`,
    `b[0xf980+0x2c8]=1`, registers `0x1e037ce` and `0x1e03b06`.
  - Extra blocks from `0x1e050d0` when `b[0xf980+155]` (`0xfa1b`) != 0:
    `0x58c` → file `0x2b061`, 32 B (iface 1 alt0/alt1 vendor `ff/47/d0`,
    alt1 bulk OUT `0x03` 228 B, IN `0x83` 64 B = Xbox GIP); default → USB
    Audio/UAC descriptors around files `0x27c53`/`0x27d13`/`0x27e00`.
- **HID report descriptor byte ranges (corrected):**
  - Composite set at file `0x2fdd5` (VA `0x1e2fe95`, 214 B): keyboard RID3
    starts `0x2fdd5` (67 B, `05 01 09 06 a1 01 85 03`), consumer RID2 starts
    `0x2fe18` (30 B, `06 0c 00 09 01 a1 01 85 02`), mouse RID9 starts
    `0x2fe36` (70 B, `05 01 09 02 a1 01 85 09`), vendor `0xFFF0` starts
    `0x2fe7c` (47 B, `06 f0 ff 09 40 a1 01 ...`).
  - 177 B gamepad `0x2fc72`; 166 B gamepad `0x2fbcc`; 283 B Xbox-style
    `0x30450`; 78 B plain `0x2f521`. Additional second-composite/Xbox
    variants `0x30627..0x315c7` exist in rodata (selection not seen here).
  - SDP name/record table (not report descriptors): `0x1e3004c`
    (`HORIPAD STEAM`), `0x1e3013c` (`Xbox Bluetooth Gamepad`), `0x1e3022c`
    (`Game Pair Mode`), `0x1e3031c` (`GameSir-G7 Pro`) with selection code at
    `0x1e0eb38..0x1e0ec5c` and `0x1e10b0a..0x1e10b42`.
- **Mode-flag ↔ reset function ↔ PID ↔ name mapping (verified):**
  - Mode flags (`0xf980+`): `0x580`, `0x588`, `0x58c`, `0x590` (companion),
    `0x41c`, `0x420`, `0x32c` (GIP sub-variant).
  - Reset/handler functions:
    - `0x1e016ec` logs `"Enter XBox Usb Reset!\n"` (`0x1e257ad`): clears
      `0x41c`/`0x588`/`0x420`, sets **`0x58c=1`, `0x590=1`**; calls
      `0x1e00d4c`, `0x1e00d6a`, `0x1e00dec`, `0x1e012ce(0,14)`,
      `0x1e01660` (if `b[155]!=0`), `0x1e0167a`, `0x1e016ba(4)`, logs, jumps
      `0x1e476f8`. Xrefs `0x1e01832, 0x1e025c8, 0x1e033b4, 0x1e184a4,
      0x1e184f2, 0x1e1854a, 0x1e185d8, 0x1e18e96, 0x1e18e9c`.
    - `0x1e024e4` logs `"Enter Xinput Usb Reset!\n"` (`0x1e25794`): clears
      `0x41c`/`0x420`/`0x58c`/`0x590`, sets **`0x588=1`**. Xrefs
      `0x1e02546, 0x1e14838, 0x1e1837a, 0x1e185a0, 0x1e19592`.
    - `0x1e024a0` logs `"Enter XinputHid Usb Reset!\n"` (`0x1e257c4`):
      clears `0x41c`/`0x588`/`0x58c`/`0x590`, sets **`0x420=1`**. Xrefs
      `0x1e0254c, 0x1e148ae, 0x1e18c48, 0x1e195a4`.
    - Init `0x1e0c152..0x1e0c170` clears all four and sets `0x58c=1, 0x590=1`
      (default Xbox USB).
    - `0x1e0c1d2` (app init, if `b[146]==6` and `b[158]!=1`, after poll loop
      `([0xf980+1496]&5)==5`) sets **`0x580=1`**, `b[1592]=1`, clears
      `0x58c`; timeout log at `0x1e0c1b6`.
    - Mode-switch state machine `0x1e0f876..0x1e0fa66` (switch on `b[149]`):
      `0x1e0f888`→`0x41c=1` (clears `0x588`/`0x58c`/`0x420`);
      `0x1e0f93c`→`0x420=1` (clears `0x41c`/`0x588`/`0x58c`, `0x590=0`);
      `0x1e0f9a4`→`0x588=1, 0x590=1`; `0x1e0fa1e`→`0x58c=1,0x590=1`.
  - Resulting USB identities (all VID `0x3537`, bcdDevice `0x0255`):
    `0x580` → PID `0x5437` ("wire dinput test mode" `0x1e0c31a`);
    `0x588` → PID `0x100a` ("wire xinput" / Xinput Usb Reset);
    `0x58c`+`0x32c` → PID `0x0158`, `0x58c` alone → PID `0x1003` (XBox USB);
    `0x420` → PID `0x6700` (XinputHid Usb); `0x41c`/default → PID `0x1022`.
  - Mode names `b[141]=b[146]` switch `0x1e0c2e0` (`tbb 0x1e0c2e8`, string
    base `0x1e279d0`): 0 `"wire pc\n"`, 1 `"wire ps4 \n"`, 2
    `"wireless pc\n"`, 3 `"wireless ps4\n"`, 4/5 no log, 6 checks `0x580` →
    `"wire dinput test mode\n"` else `0x588` → `"wire xinput\n"`, 7 by
    `b[118]`: 5 → `"bt xinput mode index=%x\n"` (arg `b[142]`), 3 →
    `"bt dinput mode index=%x\n"` (arg `b[143]`), 1 → `"wireless 24g Mode\n"`.
    `b[141]` set to `b[146]` (0..7); modified at `0x1e0dbf6` (7→6) and
    `0x1e0dc32` (→7, logs `wireless pc/ps4/ps5 status init`).
  - Strings `unsupported usb mode %x, fall back to GIP` (`0x1e2d0cc`),
    `xinputhid app mode` (`0x1e28f50`), `xinput app mode` (`0x1e28701`),
    `android mode change ` (`0x1e294d3`).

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

### 4.12 Profile config, remap descriptors, logical input state, report pipeline

Decoded from `0x1e57208` (per-tick input/profile/report processor, Kuna +
Ghidra + **vendor disassembly**, cross-checked; `r13 = 0xf980` RAM base,
`r9` = profile config pointer, `r8 = r13+0x1b9c = 0x1151c`). Helper functions
confirmed with Ghidra: `0x1e1ab2c`, `0x1e1ac2e`, `0x1e1ac50`, `0x1e1b452`,
`0x1e1b7e4`, `0x1e1ad48`, `0x1e1b046`, `0x1e1adc6/adec/adfa/ae20`,
`0x1e19f2e`, `0x1e19f92` (jump-table dispatch), `0x1e1a028`, `0x1e1a0b0`..
`0x1e1a3c2`.

> **Decoder warning**: `lb.z rA,[rB+imm]` at `0x1e0216e`, `0x1e589bc`,
> `0x1e19f6c` is really `imm8` (vendor: `+162`/`+163`), not the 12-bit
> `+0xa02`/`+0xa03` that pi32d/Ghidra/Kuna/SLEIGH print (see note 06). The
> paired `sb` writes at `0x1e589ce/d2` are `b[r13+162]`/`b[r13+163]` =
> `b[0xfa22]`/`b[0xfa23]`. All profile-index accesses below are the true
> `0xf980+0xa2` / `+0xa3` = `0xfa22`/`0xfa23` addresses.

- **Profile config table** `0x1e26fb0` (flash file offset `0x26ef0`), read by
  `0x1e02168`: `r0 = b[0xfa22]` (`b[0xf980+0xa2]`), `r0 -= 1`; if
  `uxtb(r0) > 4` it falls back to index `16` (computed as `0x3050+0x136c0 =
  0x16710` truncated to low byte `0x10`), else indexes the table with the
  subtract-1 value. So profiles **1..5** use table entries 0..4; every other
  value (0 or >5) uses entry 16. Entries:
  - 0..4 (profiles 1..5): RAM `0x16710, 0x168f0, 0x16ad0, 0x16cb0, 0x16e90`
    — five **0x1e0-byte profile structs** in RAM (stride `0x1e0`), populated at
    runtime (not in `app.bin`; init still to trace).
  - 5..7: `0`.
  - 8..14: `0x11460, 0x11464, 0x11468, 0x1146c, 0x11470, 0x11474, 0x11478`.
  - 15: `0x11494`; 16: `0x11498`; 17: `0x1149c`; 18: `0x114a4`;
    19: `0x114ac`; 20: `0x114b0`; 21: `0x114b4`; 22: `0x1145c`;
    23: `0x1147c`; 24: `0x11484`; 25: `0x1148c`; 26: `0x11490`;
    27..31: `0x1145c`.
    Note `0x11498+0x84 = 0x1151c` (input-state struct below), so the small
    entries are not profile structs; gating/usage for non-1..5 modes is still
    open.
  - `0x1e19f66` is a duplicate lookup using `b[0xfa23]` (`+0xa3`).
  - **Profile init/defaults** (`0x1e0a93c..0x1e0ab8c`, called after dongle
    init zeroes 2911 B at `0x136c0`): `0x1e0a93c` copies four 124-byte
    chunks into `0x17070..0x17260`, sets `+0x3ba1=0`, `+0x3ba2=1`,
    `+0x3ba3..+0x3ba5=0xff`; `0x1e0a9a8` sets per-profile fields
    `+0x20..+0x23=75`, `+0x24=0`, `+0x25=0`, `+0x26=1`, `+0x27=50`,
    `+0x28=50`, `+0x29=0`, `+0x2a=2`, `+0x30=1`; `0x1e0a9e8` initializes
    16 button descriptors (`P_k[1]=10`); `0x1e0aa42` two trigger
    descriptors at `+0xcc/+0xe8`; `0x1e0aaaa` slots 16..19
    (`P[1]=10,P[2]=1,P[3]=IDs 17,31,18,32`); `0x1e0aaf4` two axis
    descriptors; `0x1e0ab40` two action descriptors; `0x1e0ab8c` tail
    bytes at `0x17266`. Profiles are RAM-resident defaults; the action-save
    helper `0x1e0041c` queues a 16-byte runtime message at `S+0xaa8`
    via `0x1e003c6` on `[S+0x540]`, not flash. No persistent profile blob
    found in VM or backup (profiles appear runtime-only; any hidden
    persistence path remains open).
  - **Profile switch** `0x1e0254e(force)`: returns 0 if `b[S+0x360]!=0` or
    `b[S+0x424]&1`; resolves profile and profile 5 (`0x16e90`) via
    `0x1e021c4` validity check; `force!=0` logs `"Exit App Enter Xinput"`
    (`0x1e257e0`), calls `0x1e0253a` when `b[S+0x58c]!=0`, and when
    profile invalid and `(b[0x420]|b[0x588])&1` with `b[0xc8]==4` calls
    `0x1e016ec` (Xbox USB reset).
- **Profile struct layout** (offsets from `r9`; `r6 = r9+0x24`):
  - `r6+0`/`r6+1` (`r9+0x24`/`+0x25`): axis mode selector bytes (compared to
    1 / 2 in the snapshot block at `0x1e58be2`).
  - `r6+7`/`r6+8` (`r9+0x2b`/`+0x2c`): both must be `1` for the input-state
    snapshot block (`0x1e58b2c..0x1e58bde`) to run; otherwise jumps to the
    `r6+0` mode logic at `0x1e58be2`.
  - `r6+9` (`r9+0x2d`): enables a 4-way priority latch over the first four
    logical key fields (`0x1151c..0x11522`), tracking state `b[0xf980+0xaa]`
    and forcing the selected field to `1023` (`0x1e58d96..0x1e58e58`).
  - `r9+0x2e`: checked by `0x1e1ac2e` when `b[0xf980+0x8d] < 8` (otherwise
    byte `r9+0` is checked).
  - `r9+0x40..+0xcb`: **20 × 7-byte button descriptors** (stride 7). Slot→
    logical ID map: slots 0..15 (offsets `0x40..0xa9`) = IDs 1..16; slot 16
    (`0xb0`) = ID 17; slot 17 (`0xb7`) = ID 31; slot 18 (`0xbe`) = ID 18;
    slot 19 (`0xc5`) = ID 32. The ID17/18/31/32 block is skipped when
    `b[0xf980+0x1a7c]` (= `b[0x113fc]`) is nonzero.
    - `0x1e1ab2c(desc, state, id[, state])` processes each descriptor. It
      first calls `0x1e19f2e` on bytes 2..5 — returns 1 when first byte is
      nonzero and one of the next 3 is `0xE6` (230). The same test is run
      earlier over all descriptors at `0x1e5858e..0x1e58716` to build the
      bitmask `dword[0x11570]` (bits map in descriptor-call order: IDs 1..8 →
      bits 0..7, IDs 9..16 → bits 14..21, IDs 17/31/18/32 → bits
      8/9/10/11, plus two extra bytes `r9+0xd3`→bit 12 and `r9+0xef`→bit13).
      (Vendor-verified descriptor offsets tested for `0xE6`: slots 0..15 at
      `profile+0x42..+0xab` stride 7, slot16 `+0xb2`, slot17 `+0xb9`, slot18
      `+0xc0`, slot19 `+0xc7`, extras `+0xd3`, `+0xef`; the descriptor
      *pointer* passed is `desc+2..+5`.)
    - Descriptor bytes used (see §4.12.2): `desc[0]` action-mode/type
      (`==1` → custom toggle path), `desc[1]` value/threshold, `desc[2]`
      remap enable, `desc[3..5]` three action bytes executed via
      `0x1e1aaca(desc+2, value)`, `desc[6]` latch enable (`0x1e1a028`/
      `0x1e1a0b0`/`0x1e1a228`/`0x1e1a3c2` with mask `0x3ff`). Result is
      max-merged into an output halfword via `0x1e1ab10`.
  - `r9+0xcc` / `+0xe8`: **two 28-byte (`0x1c`) trigger descriptors** passed
    to `0x1e1ac50(desc, state, 19/20)` (desc1 base `r9+0xcc`, desc2 base
    `r9+0xe8`; same general shape as `0x1e1ab2c`: bytes 0,1,7,11..; see
    §4.12.2: `desc[7]` is remap enable, not a table index; table is
    `0x1e1a028`).
    - Trigger mixing blocks `0x1e59090` (desc1) / `0x1e59106` (desc2):
      desc1 byte `r9+0xd8` (= `r6+0xb4`) **signed < 0** enables mixing;
      toggled by `b[0xf980+0x5f8]&1`; percent bytes `r9+0xd9`/`+0xda`; scale
      `0x3ff*percent/100`; output `h[0x107ce]` (0xf980+0xe4e); `key1 byte`
      `b[0xf980+0x5d9]&0x10` sets `b[0xf980+0x624]=1`.
      Desc2 byte `r9+0xf4` (= `r6+0xd0`) signed < 0 enables mixing; toggled
      by `b[0xf980+0x5fc]&1`; percent bytes `r9+0xf5`/`+0xf6`; output
      `h[0x107cf]`; `b[0x5d9]&0x20` sets `b[0x624]=1`. When both desc bytes
      are >= 0, `b[0x624]=0`.
  - `r9+0x13c` / `+0x15c`: 32-byte axis-output descriptors passed to
    `0x1e1b452(desc, state, side=1/2)`:
    - byte0 enable; byte1 toggles `0x11854`/`0x118f0` and state flags;
      byte2 enable → `0x1e1adc6(0x11834/0x118d0, desc[3], desc[4])`,
      `0x1e1adec(desc[5], desc[6])`, `0x1e1adfa(0x10e8c/0x10eda,
      desc[3], desc[4])`, `0x1e1ae20(desc[5], desc[6])`;
    - byte7 enable → copies 10 bytes `desc[10..19]` interleaved into
      `0x118c5..0x118ce` (side1) / `0x11961..0x1196a` (side2), calls
      `0x1127a8(dst, 0xb)`;
    - byte0x14 enable and (`desc[0x19]` is 3 or 4 with bytes `0x1b..0x1f`
      all in `0x32..0xe5`) → `0x1e1b046(desc+0x14, x, y, extra)` (4 args;
      `flag`/`side` are on the caller stack, see §4.12.2); otherwise falls
      through to `0x1e1ad48(x, y, side)` with x/y = signed words
      `state+0x30/+0x32` (side1) or `state+0x34/+0x36` (side2) and extra =
      `state+0x50`/`state+0x52`.
    - `0x1e1ad48` clips each signed addition to ±32768 and accumulates at
      `0x11634` (side1 words 0/2) and `0x11638` (side2 words 4/6)
      (`r13+7348..7354`); consumed by the axis smoothing filter at
      `0xf980+0x1ac..0x1ba` (`0xfb2c..0xfb3a`) around `0x1e59306..0x1e59460`.
  - `r9+0x19c` / `+0x1be`: 32-byte descriptors passed to `0x1e1b7e4(desc,
    out, 4/5)` with outputs `b[0xf980+0xab]` (`0xfa2b`) /
    `b[0xf980+0xac]` (`0xfa2c`); see §4.12.2 for the verified type dispatch
    (`desc[0]`: 1 raw key via `tbh 0x1e1b82a`, 2 edge via `tbh 0x1e1b88e`,
    3 constant 1, other/0 result 0) and the curve/ramp body; the old
    "case 1/2 -> 0x1e1ad48, case 3 -> rumble, case 4 -> 0x1e1ae32" summary
    here was a misread of the indirect `tbh` tables and is superseded.
- **Logical input state `0x1151c`** (`r8`, 104 bytes, zeroed every cycle at
  `0x1e5857a`, `0x1e58584` resolved `memset` = `0x1127b4`):
  - Key1 bits 0..11 → `state+0x00..+0x16` = `0x3ff` (via halfword indices
    `0xdce..0xdd9`); bits 12/13 → `h[0xfb0c]`/`h[0xfb0e]` (`state+0x18/+0x1a`);
    bits 14..17 → `state+0x1c..+0x22` = `0x3ff`; `state+0x24/+0x26` zeroed;
    bits 18..21 → `state+0x28..+0x2e` = `0x3ff`
    (`0x1e58722..0x1e5887e`; vendor-scaled `h[r13+r0<<1]`).
  - Snapshot `0x1e58884..0x1e58920`: `+0x30..+0x36 = h[0xfb10..0xfb16]`;
    `+0x38 = h[0xfb10]` duplicate (delay-slot at `0x1e588cc` stores the old
    r4 before `0x1e588c8` reloads `r4=0x11854`); `+0x48/+0x4a/+0x4c/+0x4e =
    h[0xfb1c],h[0xfb1e],h[0xfb18],h[0xfb1a]`; `+0x50 = h[0x1186a]` if
    `b[0x11854]|b[0x11f7c]` else `h[0x10eae]`; `+0x52 = h[0x11906]` if
    `b[0x118f0]|b[0x11f7c]` else `h[0x10efc]`; `+0x44..+0x47 =
    b[0xf99c],b[0xf99b],b[0xf999],b[0xf99a]` (then r0=`0xf998`).
  - Trigger-percent overrides `0x1e58924..0x1e5899a`: if `b[0xfe85]` →
    `state+0x46 = h[state+0x18]*100/1023` (if nonzero `b[0xf980+0x340]=1`),
    else if `b[0xfe87]` → `state+0x46=b[0xf99c]`; clear
    `b[0xf980+0x33c]=0`; if `b[0xfe86]` →
    `state+0x47 = h[state+0x1a]*100/1023` (if nonzero `b[0xf980+0x33c]=1`),
    else if `b[0xfe88]` → `state+0x47=b[0xf99b]`.
  - `dword[0x11570]` (`r13+7152`) = special-action bitmask built from the
    descriptor `0xE6` test, consumed by the report builder.
- **Profile hotkey switch `0x1e589ac..0x1e58af2`** (`r2 = key1`):
  `(key1 & 0x420000)==0x420000`→1; `(key1 & 0x408000)==0x408000`→2;
  `(key1 & 0x404000)==0x404000`→3; `(key1 & 0x410000)==0x410000`→4.
  If current `b[0xfa22] != N`: `b[0xf980+0x678]=1`; `b[0xfa22]=b[0xfa23]=N`;
  if `!b[0xf980+0x1fed] && b[0xf980+0x85] && b[0xf980+0x90]!=2` call
  `0x1e0254e(1)` (resolved; raw pseudo-target `0x1c54552`); then
  `dword[0x11a00] |= 0x20000` and `b[0xf980+0x7b]=N`; call `0x1e19f4c`
  (resolved; raw `0x1c6c010`) and common tail at `0x1e58af2`: if
  `b[0xf980+0x678]!=0` → clear it, call `0x1e0041c(1, 0x1600, &b[0xfa22], 1,
  [sp]=0)` (resolved; raw `0x1c524e0`). Output/remap array `0x11604`
  (132 B = `0x84`) is then zeroed via `0x1e58b28`→`0x1127b4` and its
  pointer stored `[sp+0x54]` at `0x1e58b26`.
- **Report block `0x10cfc..0x10d05`** (`r7 = r13+0x137c`), reset at
  `0x1e5953c..5c`: `[0]=1`, `[1..4]=0x80`, `[5..7]=0`:
  - `b[0x10d01]` hat/flags: if key1 dword bit22 set (4-byte jmnz at
    `0x1e59562`, key1 bit22 = dpad?) → `0xf`; else bitmask from output slots
    `h[0x11604,06,08,0a]` nonzero → bits 0..3, looked up in `tbh` table at
    `0x1e595a0` (16-bit entries: `0x15,0x84f,0x15,0x11,0xf,0x304,0xf,0x852,
    0x306,0x855,0x306,0x858,0x11,0x304,0xf`; targets = `0x1e595a0+2*e`,
    entries ≥0x300 are local stubs that set `r6` = hat value and jump to
    0x1e595ca): mask→hat: 0→0xf, 1→0, 2→4, 3→0, 4→0xf, 5→7, 6→5, 7→7,
    8→2, 9→1, 10→3, 11→1, 12→6, 13→0xf, 14→5, 15→7. When key1 bit22 == 0,
    `b[0x10d01] |= 0x20` if `h[0x107d0]`, `|=0x40` if `h[0x107d1]`,
    `|=0x80` if `h[0x107d3]`, `|=0x10` if `h[0x107d2]`.
  - `b[0x10d02]` button bitmap: bit0 `h[0x107c6]`, bit1 `h[0x107c7]`, bit6
    `h[0x107c8]`, bit7 `h[0x107c9]` (all nonzero tests); bit2
    `h[0x107ce]!=0`, bit3 `h[0x107cf]!=0`, bit5 `h[0x107d8]!=0`, bit4
    `h[0x107d7]!=0`.
  - `b[0x10d03]`: if `h[0x107d6]!=0` → `3` if `h[0x107d9]!=0` else `1`;
    else `2` if `h[0x107d9]!=0` else `0`.
  - `b[0x10d04] = h[0x107ce]!=0 ? h[0x107ce]*0xff/0x3ff : 0`;
    `b[0x10d05] = h[0x107cf]!=0 ? h[0x107cf]*0xff/0x3ff : 0`.
  - Axis bytes at `0x1e5975a..`: `b[0x10cfd]=(h[0x11634]>>8)+0x80`;
    `b[0x10cfe]=((h[0x11636]>>8)^0x7f)` if `h[0x11636]>>8 != 0` else `0x80`;
    `b[0x10cff]=(h[0x11638]>>8)+0x80`;
    `b[0x10d00]=((h[0x1163a]>>8)^0x7f)` if `h[0x1163a]>>8 != 0` else `0x80`.
  - Axis smoothing `0x1e59306..0x1e59444`: 2-tap average of
    `h[0x11634..0x1163a]` with previous `h[0xfb2c..0xfb32]` stored to
    `h[0xfb34..0xfb3a]`; previous updated from current; optional 8-byte
    filter compare against `b[0xf980+0x8d7..0x8de]` calling resolved
    `0x1e1d4e2` (raw pseudo `0x1c6f5a6`).
  - After `0x1e597b0` the per-mode report builders run (mode 6/5/8/4/PID5437),
    then all modes converge on the shared post-report tail `0x1e59dd6`
    (telemetry/feature/profile processing, NOT a default report path).
    Full verified layouts are in §4.12.1 below.
  - The `0x10cfc` block is the internal gamepad state later serialized into
    the HID/GIP report; exact packet id/field mapping to the USB/BT descriptors
    is still to confirm (`0x1e59576` also handles the gyro-equipped `0x10086==3`
    path and vendor report pieces at `0x1021d`/`0x1025f`).

#### 4.12.1 Report builders, protocol modes and mode↔PID map (vendor-verified)

All addresses from vendor `pi32v2-objdump` (`app.dis`) + `vdis.py`, cross-checked
against pi32d where decoder bugs allow (`sbs.py`). `r13 = 0xf980`.

**Mode/protocol dispatch at `0x1e597b0`** (corrected): `b[0x588]` (mode6) →
`0x1e597ba`; else `b[0x41c]` (mode5) → `0x1e59864`; else `b[0x420]` (mode8) →
`0x1e598c2`; else `b[0x58c]` (mode4) → `0x1e59936`; else `b[0x580]` (PID
0x5437) → `0x1e59cc8`; else common tail `0x1e59dd6`.
- `0x1e0212c` returns the mode enum: `b[0x58c]`→4, `b[0x588]`→6, `b[0x41c]`→5,
  `b[0x420]`→8, else `0xff`.
- Mode ↔ USB device descriptor (table `0x1e28866`, 18-byte records, VID 0x3537,
  bcdDevice 0x0255): default/base PID 0x1022; `+0x24` PID 0x1003 (mode4
  `b[0x32c]==0`); `+0x36` PID 0x0158 (mode4 `b[0x32c]!=0`); `+0xfc` PID
  0x100a (mode6, bcdUSB 0x0200); `+0x10e` PID 0x6700 (mode8, bcdUSB 0x0200);
  `0x1e264d1` PID 0x5437 (`b[0x580]`, selected by `0x1e00d6a`). Separate
  table entry `0x1e28878` VID 0x2c16 PID 0xc001 (unrelated). Mode6 copies the
  Unicode product string `0x1e26270` = "Xbox 360 Controller for Windows"
  (`0x1e00dec`).
- Mode5 `b[0x41c]` corresponds to the base PID 0x1022.

**Shared report buffers / helpers**:
- Shared 64-byte outgoing report buffer `0x109fc` (`r13+4220`); `memcpy`
  `0x1127a8(dst,src,len)`, `memset` `0x1127b4`.
- Send wrapper `0x1e1db5c(r0=2, r1=buf, r2=len)` → tail-calls transport
  `0x1e04a1c(r0=0, r1=r0, r2=r1, r3=r2)` (payload length = 3rd arg).
- `0x1e1db20(r0)` sets state flags `b[0xf980+190..192]`.
- `0x1e1dc72(buf,len)` counts differing bytes vs previous report buffer
  `0x1080d`; `0x1e020ba(prev,len,cur)` processes a changed report (pending
  exact semantics: copies/sends).
- `0x1e1dc26(ptr16B, &w0, &w1, &w2)` = 3-channel signed16 smoother; internals
  in `0x1e1dbd2` still pending.
- Internal report `0x10cfc` and logical output array `0x11604..0x11688`:
  ID1..32 halfwords at `0x11604..0x1162a`; triggers `0x1161c/0x1161e`; axes
  `0x11634..0x1163a`. Internal report: `[0]=1`, `[1..4]` centered axes,
  `[5]` hat+ID9..12 flags, `[6]` ID5..8/13?, `[7]` ID13/16, `[8]`=trig1,
  `[9]`=trig2. Helpers `0x1e1ab10` (ID→ptr), `0x1e1ab2c` (max-merge).
- Stack slots set up at `0x1e595d2..0x1e597b0`: `[sp+84]=&0x11604` (overwritten
  to `0x10777` in mode4); `[sp+72]=h[0x11634]`, `[sp+76]=hi`,
  `[sp+64]=h[0x11636]`, `[sp+56]=hi`, `[sp+68]=h[0x11638]`,
  `[sp+60]=hi+0x80`; ax3 full in r7/r9, hi in r8; `[sp+36]=ID5`,
  `[sp+40]=ID7`, `[sp+28]=ID6`, `[sp+32]=ID8`, `[sp+44]=ID19`,
  `[sp+52]=trig1 byte = ID19*255/1023`, r10 = trig2 byte = ID20*255/1023;
  `[sp+16]=ID14`, `[sp+20]=ID15`, `[sp+12]=ID13`, `[sp+24]=ID16`,
  `[sp+8]=key1&0x400000` (bit22).

**Mode 6 — XInput, `b[0x588]`, PID 0x100a** (20-byte report at `0x10524`,
copied 20 B → `0x109fc`):
- `[0]=0`, `[1]=0x14`, `[2]` = XInput dpad nibble | `ID15?0x10` |
  `ID14?0x20` | `ID7?0x40` | `ID8?0x80`.
- XInput dpad table `0x1e59850` (8 entries; index = hat&0xF, hat 8..15 via
  `sextra(hat,0,4)<0` → 0): hat 0→1, 1→9, 2→8, 3→10, 4→2, 5→6, 6→4, 7→5,
  8..15→0.
  Internal hat table `0x1e595a0` (key1&0xF): 0→15, 1→0, 2→4, 3→0, 4→6, 5→7,
  6→5, 7→7, 8→2, 9→1, 10→3, 11→1, 12→6, 13→15, 14→5, 15→7; key1 bit22
  forces hat=15.
- `[3]` = `(ID5?1)|(ID6?2)|(ID13?4)|(ID9?0x10)|(ID10?0x20)|(ID11?0x40)|
  (ID12?0x80)`; bit3 always 0. Signed-gate at `0x1e5980e..3a`: if
  `r6.b0 >= 16`, remaps internal `[5]` high flags: `ID9→0x20`, `ID10→0x40`,
  `ID11→0x10`, `ID12→0x80` → output `0x10/0x20/0x40/0x80`; if `r6<16`,
  `r0 = (r0 & 0x7f) | 0x80` (i.e. bit7 set when hat present? verify).
- `[4]=trig1 byte [sp+52]`, `[5]=trig2 byte r10`; `[6..7]=h[0x11634]` LE,
  `[8..9]=h[0x11636]` LE, `[10]=h[0x11638]` low, `[11]=(h[0x11638]>>8)+0x80`,
  `[12..13]=h[0x1163a]` LE, `[14..19]=0`.
- After copy: `0x1e1db20(r11 & 2)`, telemetry increments (`0x1e59d9c..`),
  then tail `0x1e59dd6`.

**Mode 8 — `b[0x420]`, PID 0x6700** (report at `0x10478`):
- `[0]=1`.
- `[1..2]=h[0x11634]+0x8000` LE, `[3..4]=h[0x11636]^0x7fff` LE,
  `[5..6]=h[0x11638]+0x8000` LE, `[7..8]=h[0x1163a]^0x7fff` LE.
- `[9..10]=ID19 clamp≤0x3ff` LE, `[11..12]=ID20 clamp≤0x3ff` LE.
- `[13]`=hat via `tbh 0x1e5991e` (mask ID1..4 mask-1): 1→1, 2→5, 3→0, 4→7,
  5→8, 6→6, 7→0, 8→3, 9→2, 10→4, else 0.
- `[14..15]` 16-bit LE button mask: `0x0001=ID9`, `0x0002=ID10`,
  `0x0008=ID11`, `0x0010=ID12`, `0x0040=ID5`, `0x0080=ID6`,
  `0x0400=ID14`, `0x0800=ID15`, `0x1000=ID13`, `0x2000=ID7`,
  `0x4000=ID8`.
- `[16]=ID16?1:0`.

**Mode 4 — `b[0x58c]`, PID 0x1003 (`b[0x32c]==0`) / PID 0x0158 (`b[0x32c]!=0`)**:
- Struct A at `0x10777` (`r13+3575`, 32 B):
  - `[0]=(ID9?0x10)|(ID10?0x20)|(ID11?0x40)|(ID12?0x80)|(ID15?0x04)|(ID14?0x08)`
  - `[1]=(ID1?1)|(ID2?2)|(ID3?4)|(ID4?8)|(ID5?0x10)|(ID6?0x20)|(ID7?0x40)|(ID8?0x80)`
    (key1 bit22 skips ID1..4 mask)
  - `[2..3]=ID19 raw LE16`; `[4..5]=ID20 raw LE16`;
    `[6..7]=h[0x11634]` LE; `[8..9]=h[0x11636]` LE;
    `[10]=h[0x11638]` low; `[11]=(h[0x11638]>>8)+0x80`;
    `[12..13]=h[0x1163a]` LE; `[14]=ID16?1:0`; `b[0xfcec]=1` if ID13.
- Variant B (`b[0x32c]!=0`, PID 0x0158) jumps `0x1e5a910`: `r4=[sp+84]`
  (`0x10777`); `0x1e1dc72(0x10777,32)`; if changed →
  `0x1e020ba(0x1080d,32,0x10777)`; sets `b[0xfcb4]=1`, `b[0xfce4]=1`.
- Variant A (`b[0x32c]==0`, PID 0x1003) builds report2 at `0x107c0`
  (`r13+3648`, 35 B): `[0]`=ID9..15 flags & 0xFE; `[1]`=mask&0x3F;
  `[2..3]=h[0x11634]` LE; `[4..5]=ID20 raw LE16`; `[6..7]=ID19 raw LE16`;
  `[8..12]=0`; `[13]=0xb4` (180); `[14..15]=0`; `b[0x107d0]=0xc0`;
  `b[0x107d1]=0`; calls `0x1e1dc72(0x107c0,35)` then
  `0x1e020ba(0x1080d,35,0x107c0)`; sets `b[0xfcb4]`,`b[0xfce4]`; then
  `0x1e5a938` dirty handling.
- Mode4 can be bypassed if `b[0xfcb0]` nonzero → `0x1e5a962`.

**Mode 5 — `b[0x41c]`, PID 0x1022** (state `b[0x11714]`, submode `b[0x11715]`,
37-byte report `0x11724`, ready `b[0x1171c]`, 10-byte fallback `0x10294`):
- Dispatch: if `b[0x41c]==0` → next; if `b[0x11714]==0` → `0x1e59b4c`
  fallback; else if submode==2 → `0x1e5a31e` init; if submode != 1 →
  `0x1e5a34c` build; if submode==1 → `0x1e59896` init then send `0x1e5ae6c`.
- Submode1 init (`0x1e59896`) / submode2 init (`0x1e5a31e`): `b[0x11715]=0`,
  memset `0x11724,0,37`, `[0]=0x43`, `[1]=1` (submode2: `[1]=2`), `[2]=0`,
  ready=1.
- Build (`0x1e5a34c`): memset 37 B; `h[0x11724]=0xa143` (bytes 43 A1);
  `b[0x11726]=0xc8` (200); key1 mapping:
  - `[3]`: bit0=key1 b14, bit1=b15, bit3=b16, bit4=b17, bit6=b4, bit7=b5.
  - `[4]`: bit0=key1 b12, bit1=b13, bit2=b19, bit3=b20, bit4=b18,
    bit5=b6, bit6=b7, bit7=b21.
  - `[5]`: hat from key1&0xF via `tbh 0x1e5a47e`: 1→1, 2→5, 3→1, 4→7,
    5→8, 6→6, 7→8, 8→3, 9→2, 10→4, 11→2, 12→7, 13→(no store=0), 14→6,
    15→8, 0→0; plus key1 bit22→0x10, bit8→0x40, bit10→0x80.
  - `[6]`: bit0=key1 b9, bit1=key1 b11.
  - `[7..8]=h[0xfb10]` BE; `[9..10]=h[0xfb12]` BE; `[11..12]=h[0xfb14]`
    BE; `[13..14]=h[0xfb16]` BE; `[15]=h[0xfb0c]>>2`; `[16]=h[0xfb0e]>>2`.
  - `[17..18]` filter1 out1 BE from `0x10d08` bytes 7,8 as LE16;
    `[19..20]` filter1 out2 from bytes 9,10; `[21..22]` filter1 out3 from
    bytes 11,12; `[23..24]` filter2 out1 from bytes 1,2; `[25..26]` filter2
    out2 from bytes 3,4; `[27..28]` filter2 out3 from bytes 5,6. Filter calls
    `0x1e1dc26` with state structs `r13+2680` (`0x10a78`) and `r13+2696`
    (`0x10a88`).
  - `[29..36]=0`; sets ready=1.
- Fallback/telemetry (`0x1e59b4c`): clear ready; if
  `b[0x10404]|b[0x10414]==0` goto `0x1e5a656`; else zero 16-byte structs at
  `0x103f8`/`0x10408`, load internal report bytes `0x10cfd..0x10d05` into
  r12/r0/r3/r5/r6/r10/r11 and goto `0x1e5a658`. 10-byte report `0x10294`:
  `[0]=1`; `[1..3]=0`; `[4..7]=centered ax0..ax3` (r12/r0/r3/r5);
  `[8]=trig1 byte` (r6); `[9]=trig2 byte` (r10). If ID13 (`r11&1`) set
  `[2]=0x10`; `[1]` bits6/7 = ID5/ID6 from internal `[6]&3`; if internal
  `[5]>=16`, `[1]` also gets bit0=ID9 (`0x20`), bit1=ID10 (`0x40`),
  bit3=ID11 (`0x10`), bit4=ID12 (`0x80`); `[2]` =
  `(ID19?1)|(ID20?2)|(ID14?4)|(ID15?8)|(ID13?0x10)|(ID7?0x20)|(ID8?0x40)`;
  `[3]=internal [5]&0x0F` (hat); `0x1e1db20(r11 & 2)`; goto send.
- Send (`0x1e5ae6c`): if `[r13+708]` (`b[0xfc44]`) nonzero → heartbeat
  counter/call and skip; else if `b[0xfa05]!=0` and USB-ready(2) etc.; then
  if `b[0x11714]!=0`: require ready `b[0x1171c]`, clear ready, `[708]=1`,
  send 37 B `0x11724` via `0x1e1db5c(2,buf,37)`; else `[708]=1`, send 10 B
  `0x10294` via `0x1e1db5c(2,buf,10)`.

**PID 0x5437 — `b[0x580]`** (descriptor `0x1e264d1`):
- Branch `0x1e59cc8`: reset internal report `0x10cfc`: `[0]=1`,
  `[1..4]=0x80`, `[5..7]=0`; hat from key1&0xF via `tbh 0x1e59d00`: 1→0,
  2→4, 3→0, 4→2, 5→7, 6→5, 7→7, 8→2, 9→1, 10→3, 11→1, 12→6, 13→15,
  14→5, 15→7, 0→15; store hat in `[5]`.
- `[6]`: initial bits `bit0=key1 b4`, `bit1=key1 b5`, `bit6=key1 b6`,
  `bit7=key1 b7`; if key1 b12 → bit2 and `[8]=h[0xfb0c]*255/1023`; if
  b13 → bit3 and `[9]=h[0xfb0e]*255/1023`; if b19 → bit4; if b20 → bit5.
- `[5]` high bits: `bit5=key1 b14`, `bit6=key1 b15` (sign of low16),
  `bit4=key1 b16`, `bit7=key1 b17`.
- `[7]`: `bit0=key1 b18`, `bit1=key1 b21`, and if any key1 bits
  8/10/22/29/30 set: `bit3=b8`, `bit4=b10`, `bit5=b22`, `bit6=b29`,
  `bit7=b30`.
- Telemetry `0x10d08` (44 B) initialized at `0x1e5b064`: zero/dummy bytes,
  `0x10d08[0]=(key1 b9?1)|(key1 b11?2)|(key1 b24?4)|(key1 b28?8)`;
  `0x10d92` (`r13+5042`) gets `h[0xfa9a]` BE at +0/+1, `b[0xfa0c]` at +6,
  `(b[0x12019]!=0)?1:0` at +7; `b[0x10d99]`: bit1=`b[0x1201a]!=0`,
  bit2=`b[0x1001c]!=0`, bit3=`b[0x100d0]==0`.
- Axes `[1..4]` from pointer `[sp+4]` (`r5`): `[1]=b[r5+1]+0x80`;
  `[2]=((h[r5+2]>>8)^0x7f)` if high byte !=0 else `0x80`; `[3]=b[r5+5]+0x80`;
  `[4]=((h[r5+6]>>8)^0x7f)` if high byte !=0 else `0x80`.
- Copies 64 B `0x10cfc→0x109fc` via `0x1127a8` at `0x1e5b18a`; feature/rumble
  block `0x1e5b196..0x1e5b4f0` checks `b[0xfa05]`, USB ready, flags
  `b[0xfa6c]` (`r13+0x2d4`), `b[r13+2]`, `b[0xfc58]` (+0x2d8), `b[0xfc5c]`
  (+0x2dc), `b[0xfc60]` (+0x2e0), `b[0x11bc]`, `b[0x11fc]`, builds/sends
  `10 42 54 xx` 64-byte feature reports or `0x020000??` commands, may
  overwrite `0x109fc`; normal 64 B PID5437 send when no feature pending:
  `0x1e5b4de` sets `b[0x10ba]=0`, `b[0x10bb]=0xcc`, goto `0x1e5b33c`
  (`[r13+708]=1`, `r0=2,r2=64,r1=r4`) → `0x1e5b348` calls `0x1e1db5c`
  (r4 = `0x109fc`; needs final verify of `r4` live value).

**Shared descriptor-processing block `0x1e5a738..0x1e5a910`** (partially decoded):
- Checks `b[0xf980+0x988]` (`0x10308`) → optional `0x1e1d37c`;
  `0x1e02168` gets profile ptr `r12`; zeroes 8-byte output `[sp+96]`;
  `r7=r12+0x42`; calls `0x1e1d480(desc, desc[4], id, &[sp+96])` for 20 button
  descriptors IDs 1..17, 31, 18, 32, 19, 20:
  - IDs 1..17: `r7+7*(id-1)`, enable `desc+4`.
  - ID31 at `r12+0xb9` (desc ptr; enable `r12+0xbd`), ID18 at `r12+0xc0`
    (enable `+0xc4`), ID32 at `r12+0xc7` (enable `+0xcb`).
  - ID19 at `r12+0xd3` (enable `+0xd7`); ID20 at `r12+0xef` (enable `+0xf3`).
- Then `r5_r4=d[sp+96]`, `r7=r9&r8`, calls `0x1e1d3a8(r12)`; if `(r7&r5)==0`
  goto `0x1e5a9f0`; else writes report struct at `r13+2432` with
  `b[r0+8]=r10`, `b[r0+9]=r1`, `d[r0+0]=r3_r2`, `b[0xf980+162]=r11`,
  `b[0xf980+163]=r6`, goto `0x1e59250`.
- (Note: reconciled with §4.12.2: button slot base is `P_k=profile+0x40+7k`;
  the `0x1e5a738` walker points at `P_k[2]` (`profile+0x42+7k`), so
  `0x1e1d480` sees `desc=P_k+2` (`desc[0]=P_k[2]` remap enable,
  `desc[1..3]=P_k[3..5]` action bytes) and its enable arg is `desc[4]` =
  `P_k[6]` latch enable.)

**Telemetry/feature loop blocks** (partially decoded):
- `0x1e5a4d4` is the keyboard+consumer+mouse composite builder described in
  §4.12.3 (not `0x10584`; keyboard report buffer is `0x10348`, consumer report
  buffer `0x1021d`, composite mouse accumulators `0xfbd4/0xfbd6`).

#### 4.12.2 Default profiles, remap descriptors, action-byte engine and state masks (vendor-verified)

All addresses below vendor-verified (`vdis.py`) and cross-checked with pi32d
where useful; `r13 = 0xf980`. This section refines/extends §4.12 and is
authoritative where they differ (trigger `desc[7]` is remap enable, not a
table index; the table is `0x1e1a028`). Profile layout/defaults and button
slots are independently cross-checked against OpenSir's host GIP capture in
`notes/26-opensir-cross-check.md`.

**Default profile initializers** `0x1e0a93c..0x1e0ab8c` (called in dongle init
`0x1e0caa6..0x1e0cab8`; `r6 = 0x136c0`, profile1 = `r6+0x3050 = 0x16710`):
- `0x1e0a93c`: base `r6=0x136c0`; `b[+0x3ba1]=0`, `b[+0x3ba2]=1`; zero
  `b[+0x39b0]`; copy four 124-byte (`0x7c`) chunks from flash `0x1e2b9e0` /
  `0x1e2f990` into RAM `0x39b1..` (`0x17070..0x17260`, likely LED/effect
  tables); set `0x3ba3..0x3ba5 = 255`.
- `0x1e0a9a8(profile)`: `r0=profile+0x30`; sets `+0x20..+0x23=75`,
  `+0x24=0`, `+0x25=0`, `+0x26=1`, `+0x27=50`, `+0x28=50`, `+0x29=0`,
  `+0x2a=2`, `+0x30=1`.
- `0x1e0a9e8(profile)`: sets `byte[profile+0x41+7k]=10` for k=0..15 →
  descriptor `P_k[1]=10` for slots 0..15 (`P_k = profile+0x40+7k`).
- `0x1e0aa42(profile)`: trigger descriptors `profile+0xcc` / `+0xe8`
  (2 × 0x1c): desc1 `[1..6]=(10,1,5,95,0,100)`, `[12..14]=(1,10,90)`;
  desc2 identical at `+0xe9..ee` and `+0xf4..f6`.
- `0x1e0aaaa(profile)`: extra button slots k=16..19 set `P_k[1]=10`,
  `P_k[2]=1`, `P_k[3]=ID` with IDs `17,31,18,32` in slot order.
- `0x1e0aaf4(profile)`: axis descriptors `+0x13c` / `+0x15c`:
  `[0]=1, [2]=1, [3]=10, [4]=100, [5]=0, [6]=100`.
- `0x1e0ab40(profile)`: action descriptors `+0x19c` / `+0x1be`: desc1
  `+0x19c=0, +0x1a3=1, +0x1a4=0, +0x1a5=100, +0x1a6=0, +0x1a7=100`; desc2
  `+0x1be=0, +0x1c1=1, +0x1c2=5, +0x1c3=100, +0x1c4=0, +0x1c5=100`.
- `0x1e0ab8c`: writes `0x17266=1, 0x17267=10, 0x17268=1, 0x17269=100`.

**Button descriptor slots** `P_k = profile+0x40+7k`, k=0..19. Slot→ID:
k0..15 → IDs 1..16; k16 → ID17; k17 → ID31; k18 → ID18; k19 → ID32.
Snapshot caller order at `0x1e58e60..0x1e5903c`: IDs 1..16, then ID17
(`r6+140`), ID18 (`r6+154`), ID31 (`r6+147`), ID32 (`r6+161`)
(`r6=profile+0x24`); IDs 17/18/31/32 skipped if `b[0x113fc]!=0`. Trigger calls
`0x1e1ac50(profile+0xcc/+0xe8, state, 19/20)`; axis calls
`0x1e1b452(profile+0x13c/+0x15c, state, 1/2)`; action calls
`0x1e1b7e4(profile+0x19c/+0x1be, &0xfa2b/&0xfa2c, 4/5)`.
- `P[0]` action-mode/type (0 default; custom action path when `==1`),
  `P[1]` value/threshold (default 10; feeds
  `0x1e1a3b0(v) = (1000 / max(v,10)) >> 2`), `P[2]` remap enable (0 identity;
  extras 1), `P[3..5]` → three action bytes executed via
  `0x1e1aaca(desc+2, value)`, `P[6]` latch enable passed to `0x1e1d480` and
  the latch logic.

**`0x1e1ab2c(desc, state, id)` button processor**:
- `r5 = 0x1e19f92(state, id)` (logical input), `r3 = 0x1e1a028(id)` (latch
  byte ptr).
- Latch: if `b[desc+6]!=0`: calls `0x1e1a0b0(id)`; when latch ptr, logical
  input and bit-test all nonzero, toggles `b[r3]` (old 0→1, else 0); if new
  latch==0 calls `0x1e1a228(state, id, 1023)` (resets logical field to 1023).
  If `desc+6==0`, clears `b[r3]=0`.
- If `desc[0]!=1`: normal path → `h[0x1e1ab10(id)] = max(..., r5)`.
- If `desc[0]==1` custom toggle path:
  - `r5 = 0x1e1a2b0(id)` (bit from dword `0xf954`), `r3 = logical_state(id)`,
    `r2 = 0x1e1a394(id)` (per-ID counter ptr), `r0 = 0x1e1a3b0(desc[1])`.
  - if `*r2 >= r0`: `*r2 = 0`, then `0x1e1a3c2(id, bit==0 ? 1 : 0)` toggles
    that bit.
  - if input nonzero: update `b[0xfa50]` with min threshold (`83` if
    `desc[1]<=19`, `41` if `20..29`, `20` if `>=30`); if bit set `r5=input`
    else 0. If input==0, `r5=0`.
  - output is `r5` when the toggle bit is set.
- If `desc[2]==1`: if mode4 (`b[0x58c]!=0`) and `0x1e02194(desc+2)!=0` →
  own-ID max-merge via `0x1e1ab10`; else `0x1e1aaca(desc+2, r5)` executes
  action bytes `desc[3..5]`. If `desc[2]!=1` → own-ID max-merge.

**Action-byte dispatcher `0x1e1aaca(ptr, value)`** iterates the 3 bytes at
`ptr+1..ptr+3` (`r5=ptr+1`, count=3): byte 0 skip; `1..49` →
`0x1e1a4c0(byte, value)`; `50..199` → `0x1e1a6ae(&byte, value)`; `200..229` →
`0x1e1aa58(&byte, value)`; `>=230` → `0x1e1aaa0(&byte, value)`. Each
sub-helper skips when `value==0` except `0x1e1a4c0`'s max/store semantics
(check per helper).
- `0x1e1a4c0(id, val)` — `r0=action id` (1..32 valid), `r1=value` (0..1023).
  `tbb 0x1e1a4d2` (table base `0x1e1a4d4`, 32×1B, idx=`id-1`) selects a
  destination halfword `h[0xf980+2*r2]` and write mode:
  - IDs 1..8 → `r2=3650..3657` = `0x11604..0x11612` (max-update)
  - IDs 9..12 → 3664..3667 = `0x11620..0x11626` (max)
  - IDs 13..16 → 3670..3673 = `0x1162c..0x11632` (max)
  - ID17 → 3658 (`0x11614`), ID18 → 3660 (`0x11618`), ID19 → 3662
    (`0x1161c`), ID20 → 3663 (`0x1161e`), ID31 → 3659 (`0x11616`),
    ID32 → 3661 (`0x1161a`) — all max
  - ID21 → 3675 (`0x11636`, axis1) positive accumulate; ID22 → 3675 negative
  - ID23 → 3674 (`0x11634`, axis0) negative; ID24 → 3674 positive
  - ID25 → 3677 (`0x1163a`, axis3) positive; ID26 → 3677 negative
  - ID27 → 3676 (`0x11638`, axis2) negative; ID28 → 3676 positive
  - ID29 → 3679 (`0x1163e`) plain store; ID30 → 3680 (`0x11640`) plain store
  - ID0 / >32 → 3681 (`0x11642`) plain store
  - max-update `0x1e1a604`: store `h=val` only if old `h < val` (unsigned).
  - positive accumulate `0x1e1a5c6`: `h += (u32)val*32767/1023`, clamp
    `smax(32767, sum)`, store signed16.
  - negative accumulate `0x1e1a59a`: `h += -(s32)(val<<15)/1023` (signed),
    clamp `smax(-32768, sum)`.
- `0x1e1a612` keyboard enqueue: scans first zero byte in 10-byte queue
  `b[0xf980+7405..7414]` = `0x1166d..0x11676`; stores `r0` low byte, no-op if
  full. `0x1e1a670` consumer enqueue: scans first zero u16 in 2-slot queue
  `b[0xf980+7415..7418]` = `0x11677..0x1167a`, stores `r0` LE.
- `0x1e1a6ae(ptr, value)` — keyboard/consumer actions 50..155. `tbh 0x1e1a6ae`
  (table base `0x1e1a6cc`, 106×2B, idx=`byte-50`) selects a stub that either
  sets `r0` = HID keyboard usage and jumps to `0x1e1a612` (enqueue), ORs a
  modifier bit into `b[0x1166c]` (`0xf980+7404`), or sets `r0` = consumer
  usage (u16) and falls to `0x1e1a670`:
  - Keyboard usages (action → HID usage): 50→41 Esc; 51..62→58..69 F1..F12;
    63→53; 64..73→30..39 (1..0); 74→45; 75→46; 76→42; 77→43; 78→20; 79→26;
    80→8; 81→21; 82→23; 83→28; 84→24; 85→12; 86→18; 87→19; 88→47; 89→48;
    90→49; 91→57; 92→4; 93→22; 94→7; 95→9; 96→10; 97→11; 98→13; 99→14;
    100→15; 101→51; 102→52; 103→40; 105→29; 106→27; 107→6; 108→25; 109→5;
    110→17; 111→16; 112→54; 113→55; 114→56; 119→44 Space; 122→73 Insert;
    123..127→74..78; 128→82; 129→81; 130→80; 131→79; 132→83; 133..136→84..87;
    137→99; 138→88; 139→98; 140→89; 141→90; 142→91; 143→92; 144→93; 145→94;
    146→95; 147→96; 148→97.
  - Modifier actions (OR into `b[0x1166c]`): 104→bit1 (`0x02`), 115→bit5
    (`0x20`), 116→bit0 (`0x01`), 117→bit3 (`0x08`), 118→bit2 (`0x04`),
    120→bit6 (`0x40`), 121→bit4 (`0x10`).
  - Consumer usages: 149→205 Play/Pause, 150→183 Stop, 151→181 Next,
    152→182 Prev, 153→233 Vol+, 154→234 Vol-, 155→226 Mute.
- `0x1e1aa58(ptr, value)` — mouse actions 200..206 (`tbb 0x1e1aa6a`, table base
  `0x1e1aa6c`, 7×1B, base `r0=0x1167b` = 71291; `value==0` skips):
  200→`b[0x1167b] |= 1` (bit0), 201→`|= 4` (bit2), 202→`|= 2` (bit1),
  203→`|= 8` (bit3), 204→`|= 16` (bit4), 205→`b[0x11680]++` (wheel up),
  206→`b[0x11681]++` (wheel down).
- `0x1e1aaa0(ptr, value)` — `value==0` skip; 230→max-update `h[3682]`
  (`0x11644`); 231→max-update `h[3683]` (`0x11646`); other bytes no-op.

**Latch/state bit masks**:
- `0x1e1a028(id)`: latch byte ptr `0xf334+offset`: IDs 1..18 →
  `2*(id-1)` (`0xf334..0xf356`); ID19 → +40 (`0xf35c`), ID20 → +42
  (`0xf35e`), ID31 → +36 (`0xf358`), ID32 → +38 (`0xf35a`); IDs 21..30 → 0.
  (`tbb 0x1e1a036`, 32 entries.)
- `0x1e1a0b0(id)`: reads dword `0xffbc` (table `tbb 0x1e1a0c0`): ID1..8 bits
  0..7; ID9 bit14; ID10 bit15; ID11 bit16; ID12 bit17; ID13 bit18; ID14
  bit19; ID15 bit20; ID16 bit21; ID17 bit8; ID18 bit10; ID31 bit9; ID32
  bit11; **ID19 mask bits12|29 (`0x20001000`); ID20 bits13|30 (`0x40002000`)**;
  IDs 21..30 return 0.
- `0x1e1a2b0(id)`: reads bit of dword `0xf954` (`tbb 0x1e1a2c2`): ID1..8
  bits 0..7; ID9 bit14; ID10 bit15; ID11 bit16; ID12 bit17; ID13 bit20;
  ID14 bit22; ID15 bit21; **ID16 returns 0**; ID17 bit8; ID18 bit10; ID19
  bit12; ID20 bit13; IDs 21..30 0; ID31 bit9; ID32 bit11; ID33 bit18;
  ID34 bit19.
- `0x1e1a3c2(id, on)`: sets/clears same dword `0xf954` bits (`tbb 0x1e1a3d8`):
  ID1..8 bits 0..7; ID9 14; ID10 15; ID11 16; ID12 special insert bit17;
  ID13 20; ID14 22; ID15 21; **ID16 bit23**; ID17 8; ID18 10; ID19 12;
  ID20 13; ID31 9; ID32 11; ID33 18; ID34 19; IDs 21..30 no-op.
- `0x1e1a394(id)`: per-ID timer/counter pointer from table `0x1e26fd0` indexed
  `id-2`: IDs 2..34 → `0x11460, 64, 68, 6c, 70, 74, 78, (ID9)0x11494, (10)
  0x11498, (11)0x1149c, (12)0x114a4, (13)0x114ac, (14)0x114b0, (15)
  0x114b4, (16)0x1145c, (17)0x1147c, (18)0x11484, (19)0x1148c, (20)
  0x11490, 21..30 0x1145c, (31)0x11480, (32)0x11488, (33)0x114a4, (34)
  0x114a8`. ID1/out-of-range takes fallback `0x1145c` then OOB byte index
  `0x5c`. **Update source verified**: timer callback `0x1e557ac` (registered at
  `0x1e0c49c` via `0x1e481fe(func=0x36e8, period=2)`, runtime
  `0x020036e8` → listing VA `0x1e520c4+0x36e8 = 0x1e557ac`) increments all
  24 dwords starting `0xf980+6876` (`0x1145c..0x114b8`) by 1 each tick.
- `0x1e1a228(state,id,value)`: writes halfword into logical state entry for
  ID via `tbb 0x1e1a236` (same map as `0x1e19f92`).
- `0x1e02194(ptr)`: returns 1 if `ptr[0]==0` OR all `ptr[1..3]` outside
  50..229; 0 if `ptr[0]!=0` and any of `ptr[1..3]` in 50..229.
- `0x1e1ac2e(profile)`: if `b[0xfa0d]<=7` returns `b[profile+0x2e]!=0`,
  else `b[profile+0]!=0`; no direct callers found.

**Trigger descriptor processor `0x1e1ac50(desc, state, id)`** (`id=19/20`):
- `r8 = 0x1e19f92(state,id)`, `r3 = 0x1e1a028(id)`.
- Latch: `desc[11]` enable → toggle via `0x1e1a0b0(id)` /
  `0x1e1a228(state,id,1023)`; `desc[11]==0` clears latch to 0. If latch==0
  also calls `0x1e1a228(state,id,1023)` and sets `r8=1023`.
- Custom path `desc[0]==1`: bit `0x1e1a2b0(id)`, timer `0x1e1a394(id)`,
  threshold `0x1e1a3b0(desc[1])`; timeout resets counter and calls
  `0x1e1a3c2(id, bit==0?1:0)`; active input updates `b[0xfa50]` 83/41/20 by
  `desc[1]<=19/<=29/>29`; output = state if bit set else 0.
- Remap enable is `desc[7]` (`b[++r6=7]` → r6=desc+7): if ==1, mode4 +
  `0x1e02194(desc+7)` → own-ID max-merge, else `0x1e1aaca(desc+7, r8)`
  executes action bytes `desc[8..10]`; if ==0 → own-ID max-merge into
  `0x1e1ab10(id)`.
- Trigger layout: `desc[0]` type (==1 custom), `desc[1]` timing/threshold;
  `desc[7]` remap enable; `desc[8..10]` action bytes; `desc[11]` latch enable;
  `[1..6]`/`[12..14]` trigger scaling/mixing (mixing blocks `0x1e59090`
  desc1 / `0x1e59106` desc2 use `desc[0xc..0xe]`; see §4.12).

**Logical state array mapping `0x1e19f92(state,id)`** (halfwords in 0x100-B
state at `0x1151c`): IDs 1..8 → `+0x00..+0x0e`; IDs 17,31,18,32 →
`+0x10,+0x12,+0x14,+0x16`; IDs 19,20 → `+0x18,+0x1a`; IDs 9..12 →
`+0x1c..+0x22`; IDs 33/34 → `+0x24/+0x26`; IDs 13..16 →
`+0x28..+0x2e`; IDs 21..30/>34 → 0.

**Output halfword pointer table `0x1e27060`** (index id-1): IDs 1..8 →
`0x11604..0x11612`; IDs 9..12 → `0x11620..0x11626`; IDs 13..16 →
`0x1162c..0x11632`; ID17 → `0x11614`; ID18 → `0x11618`; IDs 19/20 →
`0x1161c/0x1161e`; IDs 21..30 → dummy `0x11642`; ID31 → `0x11616`;
ID32 → `0x1161a`; IDs 33/34 → `0x11628/0x1162a`.

**Axis action helper `0x1e1b046(d=desc+0x14, x, y, extra16)`** (re-verified;
sub-block `d` is 20 B, args r0=d, r1=x, r2=y, r3=extra16; caller stack
`[sp+44]=flag`, `[sp+48]=side`, `[sp+52]=arg7`):
- Branchless inversion: `y' = y ^ -((y != 0) && d[2])`;
  `x' = x ^ -((x != 0) && d[1])` (d[2] inverts y, d[1] inverts x).
- Mix `d[3]`: `<=49` → `y' = (s16)y' * d[3] / 50` (signed divide);
  `==50` no-op; `>=51` → `x' = (s16)x' * (100 - d[3]) / 50`.
- Action type `d[5]` via `tbb 0x1e1b0ae` (4×1B entries → targets
  `0x1e1b0b4/0c0/0cc/122`):
  - type 1 → `0x1e1ad48(x', y', 1)` (note side hard-coded 1)
  - type 2 → `0x1e1ad48(x', y', 2)`
  - type 3 → digital zones (below)
  - type 4 → `0x1e1ae32(x', y', d[4], 0)`
  - type 0/invalid → return 0.
- Type 3 digital zones:
  - If `x'|y' == 0`: reset state byte and 20-tick counter to 0 for that
    side/arg7 and return 0.
  - Side1 state byte `b[0xf980+462+arg7]` (`0xfb4e`), counter
    `h[0xf980+1608+2*arg7]` (`0xffc8`); side2 state byte
    `b[0xf980+464+arg7]` (`0xfb50`), counter `h[0xf980+1612+2*arg7]`
    (`0xffcc`). If state byte is 0, increment counter; at 20 set state byte=1,
    clear counter and return 0; once state byte!=0 proceed to band checks.
  - `t = (u16)d[6] * 45 / 100`. Bands on `extra16`: lower `[45-t, 135+t]`,
    middle `[135-t, 225+t]`, upper `[225-t, 315+t]`, wrap
    `(extra <= 45+t || extra >= 315-t)`.
  - Zone flags:
    - `r2` (action `d[7]`) = `y' > 200 && (d[2]==0 ? lower : upper)`
    - `r7` (action `d[8]`) = `y' < -200 && (d[2]==0 ? upper : lower)`
    - `r9` (action `d[9]`) = `x' < -200 && (d[1]==0 ? middle : wrap)`
    - `r8` (action `d[10]`) = `x' > 200 && (d[1]==0 ? wrap : middle)`
    - `r6` (action `d[11]`) = flag from caller `[sp+44]`
  - `arg7 == 0` (`1e1b2b0..`): return 1 if any active zone's `d[7..11]` byte
    == 231, else 0.
  - `arg7 != 0` (`1e1b2f4..`): for each active zone dispatch its action byte
    `d[7..11]` with value 1023 via the byte-range dispatcher (`1..49` →
    `0x1e1a4c0`, `50..199` → `0x1e1a6ae(desc+k,1023)`, `200..229` →
    `0x1e1aa58`, `>=230` → `0x1e1aaa0`); then return 0. Caller `0x1e1b452`
    passes arg7=0 and ignores the return value.

**Axis descriptors `0x1e1b452(desc, state, side)` / `0x1e1b3a8`**:
- `0x1e1b3a8` selects side1/2 x/y/extra/flag and calls `0x1e1b452`; verified
  call at `0x1e1b650..0x1e1b664`: r0=`desc+0x14`, r1=x', r2=y',
  r3=extra16, caller stack `[sp]=flag(0/1)`, `[sp+4]=side`, `[sp+8]=0`.
- Side1: flags `b[0x11854]`/`b[0x10e8c]`, extra `r8=h[state+0x50]`,
  x/y `r11/r10 = h[state+0x30]/[+0x32]`; side2: flags
  `b[0x118f0]`/`b[0x10eda]`, extra `h[state+0x52]`, x/y
  `h[state+0x34]/[+0x36]`.
- `desc[0]` enable; `desc[1]` toggles state flags/`0x11854`/`0x118f0`;
  `desc[2]` sets thresholds via
  `0x1e1adc6/0x1e1adec/0x1e1adfa/0x1e1ae20`; `desc[7]` copies 11 bytes
  (desc[10..19] interleaved with byte swap) to `0x118c5`/`0x11961` via
  `memcpy 0x1127a8`; extended branch requires `desc[0x14]!=0`,
  `desc[0x19]` in {3,4}, `desc[0x1b..0x1f]` in 50..229 (`0x32..0xe5`), then
  calls `0x1e1b046(desc+0x14, x, y, extra, side, flag)`; else fallback
  `0x1e1ad48(x,y,side)`.
- `0x1e1ad48` clips signed additions to ±32768 and accumulates at `0x11634`
  (side1 words 0/2) and `0x11638` (side2 words 4/6).
- `0x1e1adc6/adec/dfa/e20`: update per-axis state structs at
  `0x11834/0x118d0/0x10e8c/0x10eda` with min/max invariants (`adec` sets
  100/0 defaults when `r1>=r2`; `ae20` similar).

**`0x1e1ae32(x, y, scale, flag)` curve/scaled-output helper** (re-checked with
sbs):
- `scale` clamped to ≤100; if `flag==0`: `r1 = 15000 - scale*12952/100`;
  else: `r1 = 10000 / max(scale,1)`.
- Signed axis values divided by `r1` (signed16), clamped ±40-ish, mapped
  through helper `0x1e23af8` (curve LUT/approx), squared/shifted
  (`r0*r0 >> 15`, threshold `1073774591`), piecewise linear scaling via
  `*0x3000 + 0xd10?` / `14384` + 4096 clamped ≤16384 (for small values
  `r0<<12/2000`); magnitude then
  `max(26, min(scale+5,105)*200*curve/16384)` gated by product ≥ 425984.
- Sign restored from input; fixed-point fractional remainder state at
  `h[0xf980+1600]` (`0xffc0`) and `h[0xf980+1604]` (`0xffc4`); signed deltas
  accumulated into 16-bit fixed-point mouse accumulator bytes at
  `b[0x1167c..0x1167f]` (`r8+7420` X pair, `r8+7422` Y pair; high/low byte
  stores with delay slots). Exact edge-case sign branches still partial.

**Action/curve/gyro descriptor `0x1e1b7e4(desc, out_ptr, arg2=4/5)`** (re-verified):
- Early gating: if `b[0xf980+0x90]==2 && ((b[0xf980+0x58c]^1)&1)==0`, return
  without writing.
- `desc[0]` type:
  - 1: raw key level via `tbh 0x1e1b82a` (table base `0x1e1b82c`, 32×2B,
    idx=`desc[1]-1`). Map to key1 dword bits (`dword[0xf980+0x5d8]` =
    `dword[0xff58]`): ID1..8→bits 0..7; ID9..16→bits 14..21; ID17→bit8;
    ID18→bit10; ID19→bit12|bit29; ID20→bit13|bit30; IDs21..30→0;
    ID31→bit9; ID32→bit11.
  - 2: edge/rising detection via `tbh 0x1e1b88e` (base `0x1e1b890`, 32×2B,
    same bit map); tests `(key1 & changed dword[0xf980+373]=0xff54)` bit,
    returns 1 if set else 0.
  - 3: constant result 1.
  - other (0/4+): result 0 and (unless `arg2==4`) clears state, then jumps
    to common tail `0x1e1d170`.
- Result byte written to `*out_ptr` (`b[r1+0]`), then if
  `b[0xf980+1696]` (`0x10020`)==0 → exit `0x1e1d170`. If result==0 → clear
  per-side state (`arg2==4`: `b[165]=0,h[476]=0`; `arg2==5`:
  `b[166]=0,h[478]=0`) and exit `0x1e1d170`.
- Nonzero result enters complex curve/ramp body (`r14=desc+16`, state base
  `arg2==4 ? 0xf980+7156 (0x11574) : 0xf980+7160 (0x11578)`; four-pointer
  array at `0xf980+1628 (0xffdc)` = base+0,+2,+8,+10). Uses float/fixed
  helpers `0x1e11dea`, `0x1e1b7a4` (clamp scale), `0x1e1b66c` (rate/ramp),
  `0x1e1b72c`, `0x1e1b782` (float mul), `0x1e1b6e8` (fixed mul/div),
  `0x1e229d2` (float abs), `0x1e02814`, `0x1e23af8`; reads desc[1] source ID,
  desc[2] flags bits0/1, desc[3..8], desc[11..15], and sub-block desc[16..27].
  Exact sub-block math still open.

**Open questions raised by this section**:
- ID1 custom-action fallback OOB index in `0x1e1a394` (fixed by `0x1e1a394`
  fallback?); ID16 bit missing in `0x1e1a2b0` (bit23 only in `0x1e1a3c2`) —
  verify stock bug vs unused branch.
- exact `0x1e1ae32` edge cases and `0x1e1b7e4` sub-block curve/ramp math;
  consumers of `b[0xfa2b]/b[0xfa2c]`.

#### 4.12.3 Keyboard / consumer / mouse / 64-byte HID report builders (vendor-verified)

All at `r13 = 0xf980`; HID send helper `0x1e003c6(handle, buf, len)` with
`handle = dword[0xf980+1848]` (`0x100b8`, i.e. `[r5+462<<2]` = `[r5+1848]`).

**Gating in the report pipeline `0x1e594f8..0x1e59538`** (`r13=0xf980`, offsets
relative to `r13`):
- If `b[r13+864]` (abs `0xfce0`) != 0 → skip all four builders.
- Else if `b[r13+141]` (abs `0xfa0d`) <= 7 and
  `(0x53 & (1 << b[r13+141])) != 0` (i.e. `b[r13+141]` ∈ {0,1,4,6}) and
  `b[r13+133]` (abs `0xfa05`) != 0 → call `0x1e1d5a6`, `0x1e1d622`,
  `0x1e1d65a`, `0x1e1d998`.
- Else if `r8 != 0`: if `b[r13+118]` (abs `0xf9f6`) == 3 → composite path
  `0x1e5a4d4`; else if `b[r13+118] == 1` → call the four builders; otherwise
  skip. (Mode flags: `b[0x588]` mode6, `b[0x41c]` mode5, `b[0x420]` mode8,
  `b[0x58c]` mode4, `b[0x580]` PID5437 — see §4.12.1.)

**Compare/update helper `0x1e1d58c(cur, prev, len)`**: bytewise compares `cur`
vs `prev`, copies `cur`→`prev`, returns 1 if any byte differed (else 0).

**Keyboard report builder `0x1e1d5a6`** (13-byte boot-keyboard report):
- Buffer `0xf980+2504` = `0x10348`; `[0]=3`, `[1]=b[0x1166c]` (modifier),
  `[2]=0`, `[3..12]=memcpy(0x1166d,10)` (keycode queue).
- `0x1e1d4f8(state)` keyboard state/LED helper is called with `1` if
  `b[0x588]` (mode6) != 0; else with `0` if `b[0x41c]` (mode5) != 0; else if
  `b[0x420]` (mode8) == 0 → `memset(buf,0,13)`. (In mode8 with neither
  mode6/mode5 set, buffer is left as built.)
  - `0x1e1d4f8` uses `b[0x190]` (state 1/2/3), `b[0x192]` countdown, `h[590]`
    timer: scans keycode slots `0x1034b..0x10354` for the **first zero slot**
    and writes keycode `70` there (clears scan flag `r3=0`); if all 10 slots
    are nonzero it exits with `r3=1` and writes nothing. When `r0==1` it ORs
    `0x0C` into `buf[1]` (`r1+2505` = `0x10349`, modifier). State 1 advances
    to state 2 only if a zero slot was found (and clears `h[590]`); state 2
    waits for `h[590] >= 50` then sets state=3; state 3 decrements `b[192]`.
- Compare/update 13 bytes vs prev at `0xf980+2517` (`0x10355`) via
  `0x1e1d58c`; if changed send 13 bytes via `0x1e003c6(handle, buf, 13)`.

**Consumer (media) report builder `0x1e1d622`** (5-byte consumer report):
- Buffer `0xf980+2205` = `0x1021d`; `[0]=2`, `[1..4]=memcpy(0x11677,4)`
  (two u16 consumer usages from queue `0x11677..0x1167a`).
- Compare/update 5 bytes vs prev at `0x10222` (`r4+5`); if changed send
  5 bytes via `0x1e003c6`.

**Mouse report builder `0x1e1d65a`**:
- Batching counter `b[0x197]` incremented each call. Proceed if
  `b[0x164] != 0` OR counter >= 8; otherwise return.
- Buffer `0xf980+2271` = `0x1025f` (8 bytes): `[0]=9` (ID); `[1]=b[0x1167b]`
  (buttons from actions 200..206); `[2..5]` = bytes `0x1167c..0x1167f`
  (delay slot at `0x1e1d70e`: `[4]` gets old loaded byte `0x1167e`, then
  `r0=r4`); `[6]` wheel at `0xf980+2277`: `+1` if `b[0x11680] >
  prev b[195]` (increments `b[195]`), `0xff` (-1) if `b[0x11681] >
  prev b[196]` (increments `b[196]`), else 0 (updates prevs downward when
  counters are lower).
- Counter clearing on the shared path (`0x1e1d680`): paired `r0=2271 #` +
  `b[r0]=0` stores 0 using the old `r0`, so the **flush path**
  (`b[0x164]!=0`, `r0=r5+164` from `b[++r0=164]` at `0x1e1d66e`) clears
  **`b[0x164]`**, while the **8-tick path** (`r0=r5+197` at `0x1e1d67a`)
  clears **`b[0x197]`**; the next store `b[r5+2271]=9` writes the report ID.
- Compare/update 8 bytes vs prev at `0x10267` via `0x1e1d58c`; the returned
  changed flag is ORed with the four delta bytes (`buf[2..5]`), and the
  function returns unless that OR is nonzero (i.e. proceed if changed or any
  delta byte nonzero).
  - If `b[0xf980+1220]` (abs **`0xfe44`**, offset `0x4c4`) == 0 → send raw
    8-byte report via `0x1e003c6(handle, 0x1025f, 8)`.
  - Else (batched): add signed X/Y from `buf[2..5]`
    (`X = buf[2] | buf[3]<<8`, `Y = buf[4] | buf[5]<<8`) into 16-bit
    accumulators `h[0xf980+600]` (`0xfbd8`) / `h[0xf980+602]` (`0xfbda`); if
    pending flag `b[0xf980+1852]` (`0x100bc`) != 0 → return (accumulators
    still updated); else build batched format at `0x1026f`:
    `b[0x1026f] = 9` (ID), payload at `0x10270`: `[0]=b[0x1167b]` buttons,
    `[1..2]=X LE`, `[3..4]=Y LE`, `[5]=wheel b[2277]` (one padding byte
    follows, consumed with the 8-byte copy below), zero both accumulators
    `h[0xfbd8]/h[0xfbda]`, set `b[0x100bc]=1`, return.

**Composite path `0x1e5a4d4`** (when `b[0xf980+118] == 3`):
- Keyboard: report at `0x10348` with `[0]=1` (not 3), `[1]=modifier`,
  `[2]=0`, `[3..12]=10 keys`; calls `0x1e1d4f8(0)`; compare/update 13 B prev
  `0x10355`; if changed send 13 bytes via handle.
- Consumer: memset 5 B at `0x1021d`; `[0]=2`; reads two u16 usages from
  `0x11677` (`r1`) and `0x11679` (`r0`); builds button bitmap bytes:
  `b[0x1021e]` |= `2` if usage 205, `|=8` if 181, `|=4` if 182, `|=16` if
  233, `|=1` if 234; `b[0x1021f]` |= `4` if 183, `|=8` if 226; compare/update
  5 B vs prev `0x10222`; if changed send 3 bytes (`[2, byte1, byte2]`) via
  `0x1e003c6`.
- Mouse batching: `b[0xf980+194]` incremented; if `(new & 0xff) > 15` →
  `0x1e5a8d0`: reset `b[194]=0`; build at `0x1025f`: `[0]=6` (ID6), `[1]=
  b[0x1167b]`, wheel at `0x10265` (`r1+5` from 2272 → 2277) computed like the
  mouse builder (`+1`/`255`/0 with prevs `b[195]/b[196]`); goto `0x1e5abee`.
  - `0x1e5abee`: `r4=r13+2270` (`0x1025e`), converts signed accumulators
    `h[0xf980+596]` (`0xfbd4`, X) / `h[0xf980+598]` (`0xfbd6`, Y) into
    `buf[0x1025f..0x10264]` (`[2..5]` at `r4+3..+6` = X/Y LE), zeroes
    accumulators, compares 8 bytes at `0x1025f` vs prev `0x10267`; if any
    of `buf[2..5]` nonzero sends 8 bytes from `0x1025f` via handle; else
    jumps `0x1e5953c`.
  - If `b[194] <= 15`: accumulate `0x1167c..0x1167f` deltas into `h[0xfbd4]`
    (from `0x1167c/d`, `insert`) and `h[0xfbd6]` (from `0x1167e/f`), then
    goto `0x1e5953c` common tail.

**64-byte report builder `0x1e1d998`**:
- Gated by `b[0xf980+8328]` (`0x11a08`) != 0, `0x1e0952e(handle) != 0`
  (USB ready), and `h[0xf980+592]` (`0xfbd0`) >= 16. On pass: clears
  `h[0xfbd0]=0`, calls `0x1e1d7a6` and `0x1e020c6`.
- Buffer `0xf980+5116` (`0x10d7c`), 64 bytes: `[0]=16`, `[1]=0`,
  `[2]=b[0xf980+193]`, `[3]=60`, `[4]=0xe0`, `[5..28]=memcpy(0x10cfd,24)`
  (internal report payload +1), then fields from `b[0xf980+5018]`,
  `b[0xf980+8506]`, `b[0xf980+8507]`, `b[0xf980+1164]`, `b[0xb8a0]`,
  `b[0xf980+121]`, bytes `0x105da+1..11` at `[35..45]`; remaining
  axis/centered fields at `[47..59+]` built from `h[0xfb18..0xfb1e]` and
  bytes `0x10d41..` (exact tail offsets partially mapped).
- Compare/update 64 B vs prev at `r5+5180` = `0x10dbc`; if changed send
  64 bytes via `0x1e003c6`.

**`b[141]==7` profile/telemetry/feature tail (`0x1e59dd6..0x1e5a316`)**
(vendor-verified):
- `0x1e59dd6`: if `b[141]` (`0xfa0d`) != 7 → `0x1e5a316` (`call 0x1e1e096`);
  when `b[141]==7`, calls `0x1e02168` (profile ptr) and `r5 = b[profile+48]`.
- `b[118]==1` path: `b[101]` (`0xf9e5`) selects axes source
  `0x10d01`/`0x1161c/1e` vs hat/telemetry buffer `0x1e1d7a6`/`0x10d3c` (hat
  `0x10d41` via `tbb 0x1e1d7de`)/axes `0xfb0c/0e`. Builds a 19-byte report at
  `0x104ad..0x104bf`: src[0..2], BE axes, `b[0x10d1a]`, `b[155]`, `b[0xfd38]`,
  `b[202]==0`, mode code from `b[200]` (4→16, 5→12, 8→19, else 2),
  `0x1e0254e(0)|(b[0x1196d]?0x80:0)`, key1 bits (8,9,10,11,21,22), button
  mask, 2, 85, 0, `r5`. Compare/copy `0x1e1d58c(0x104ad,0x104c0,19)`; changed
  or `h[320]>=100` → `b[105]=1`, `h[320]=0`.
- 12-byte block `0x10d09..10d14` rotated 6 bytes → `0x1029e`; compare
  `0x1e1d58c(0x1029e,0x102aa,12)`; changed → `b[113]=1`.
- If `b[105]|b[113]` → `b[1248]=1`; `0x1e0952e(dword[0x100b8])` USB-ready
  predicate failure or `b[1852]` (`0x100bc`) → `b[1248]=1`; `0x1e1d4c2` queue
  count via `0x1e0fbaa` struct `0x10318`; nonzero and `h[416]>=2` →
  `b[1248]=1`, always `h[416]=0`.
- `b[118]!=1` path: 42 B `r14+1` → `0x10f2c`, report struct `0x1129c`;
  compares 9 B `0x10f2c` vs `0x1028f`, 4 B `0x112c6` vs `0x10150`, 12 B
  `0x10f38` vs `0x102f2`; any change → `b[1248]=1`/`b[113]=1`.
- Field semantics: `b[1248]=0xfe60` pending-packet flag; `b[1080]=0xfdb8`
  force/full feature append flag; `b[105]=0xf9e9` pending 19 B; `b[113]=0xf9f1`
  pending 12 B; `b[106]=0xf9ea` build state index; `h[320]=0xfc00` read
  ≥100 threshold (**writer not found in app.dis, open**); `h[416]=0xfcc0`
  timer tick counter incremented by `0x1e53012`.
- `b[141]=7` is an extended profile/telemetry/feature protocol variant (mask
  `0xac` bits 2,3,5,7 in `0x1e1e096`; timer ISR `0x1e53072` special case);
  values `{0,1,4,6}` select the generic keyboard/consumer/mouse builders at
  `0x1e594f8` (mask `0x53`); `2,3,5` share the packetizer path without
  prebuild (inferred).
- `0x1e59f8c..0x1e59ff0` reachable only from `0x1e59da0` (`[r13+708]==0`):
  sends cached 20 B report via `0x1e5a4cc` after compare/copy
  `0x109fc→0x10a3c`.

**Composite packet builder `0x1e1dd9c` and state machine `0x1e1e096`**
(vendor-verified):
- `0x1e1dd9c` (called only from `0x1e1e5f4` inside `0x1e1e096`; the latter is
  reached from `0x1e5a316`, i.e. the `b[141] != 7` branch of `0x1e59dd6`)
  uses `r8=0x136c0`, packet base `H=r12=0x146a8` (`r8+4072`), `r9=0xf980`.
- Header `H+0..H+17`:
  - `H+0 = 0x1e0eea8()` low; `H+1 = (tag>>8)+0x20`.
  - `H+6=b[0x10367]`, `H+7=b[0x10366]`.
  - `H+8=161 (0xa1)`, `H+9=17 (0x11)`.
  - `H+10=19` if `b[0xf9e9]`; 19 B copied from `0x104ad` to `H+18`, flag
    cleared, cursor → `H+37`.
  - `H+11=12` if `b[0xf9f1]`; 12 B copied from `0x1029e`, flag cleared,
    cursor `+=12`.
  - `H+12..13 = count*8`: `0x1e1d4c2` queries descriptor `0x10318`; each
    `0x1e1d4cc` copies an 8 B entry from ring `0x12158` via `0x1e0fbf2`.
  - `H+14..15` = dynamic-record length: `8` when `b[0x100bc]` set, or the
    length from `0x1e12f3c` for handle `dword[0x100b8]` when ready paths yield
    none. (`19/17/12` in the header are presence bytes, not standalone type
    bytes; the payloads are appended in order 19 B, 12 B, `count*8`, dynamic
    stream, final record.)
- Batched mouse consumption at `0x1e1de70`: if `b[0x100bc]!=0` → `H+14=8`,
  `H+15=0`, memcpy 8 B from `0x1026f` (ID `9` + buttons + X/Y LE + wheel +
  pad), clear `b[0x100bc]`, advance cursor/length +=8, jump `0x1e1df00`.
- USB dynamic stream (`0x1e1deae..`): zero 64 B stack buffer; if
  `0x1e0952e(dword[0x100b8])==0`, call `0x1e12f3c(handle,sp)`, copy returned
  bytes to output, store length at `H+14..15`.
- Tail selection `0x1e1df00`:
  - `b[0xfdb8]` (`1080`) != 0 → no tail record, `L=0`.
  - else `b[0xfdbc]` (`1084`) != 0 → cached record: type `b[0xf9d3]`, seq
    `b[0xf9d2]`, body length `b[0xf9d4]` from `0x10cbc`; `L=len+2`.
  - else `b[0xfdb4]` (`1076`) != 0 → clear it; increment `b[0xf9d2]`; emit
    type **163** + seq + **60 B** body (`0x1024f..`, `h[0xb8a6]` LE,
    `0x1089c`); cache to `0x10cbc`; set `b[0xf9d3]=163, b[0xf9d4]=60,
    b[0xfdbc]=1`; clear `h[0xfa94]`; `L=62`.
  - else poll handle `dword[0xfd78]`: if `0x1e0952e()==0` and
    `0x1e12f3c(handle,out+2)` returns `F>0`, emit type **162** + seq + `F` B
    payload; cache; set `b[0xf9d3]=162, b[0xf9d4]=F, b[0xfdbc]=1`; clear
    `h[0xfa94]`; `L=F+2`; clear `b[0xfdbc]` if
    `payload[0]==16 && payload[3]==60 && payload[4]==224`.
- Finalize: `H+16..17=L`; CRC16 via `0x1e0f444(r0=H+9,len=N)` appended after
  payload; `H+2..3=N+9`, `H+4..5=N+5`; `0x1e0ef74(low(H+2),high(H+2))`
  returns `word(H+2)+4`; `0x1e3451c(H,len)` tail-calls `[0x1fcb4]` with
  `r0=2, r1=H, r2=len`. `0x1e0eea8` combines `b[0x11688]`/`b[0x11689]` as the
  transaction tag. *(Open: why `0x1e0ef74` returns `N+13` for a CRC-terminated
  buffer of `N+11` written bytes — likely 2-byte padding/framing.)*
- `0x1e1e096` state machine (`r5=0xf980`, `r11=0x136c0`):
  - `b[0xf9f6]==1`: return if `b[0xf928]` ∈ {3,4,17} (mask `0x20018`);
    require `b[0xfa0d]` ∈ {2,3,5,7} (mask `0xac`), `b[0xfe44]!=0`,
    `b[0xf9ea]` (106) `<=4`.
  - `b[0xfdbc]` (1084)==0: check `h[0xfa94]` (276) `>=100` clears it and
    enters pending path; else if `b[0xfdb4]!=0` or `0xfd78` handle check
    returns 0 → `b[0xfe60]=1, b[0xfdb8]=1`.
  - Gate `b[1256]` / `b[109]`: `b[1256]==0` requires `r0&1`;
    `b[1256]!=0 && b[109]<6` requires `r0&1`; `b[1256]!=0 && b[109]>=6`
    uses alternate `0x1e1dca8`, `b[109]-=6`, clears `h[0xfb9e]`, increments
    `b[106]`.
  - Main `0x1e1dd9c` path clears `h[0xfb9e]`, calls builder, increments
    `b[106]`, clears `b[0xfe60]` (1248), `b[0xfdb8]` (1080), `h[0xfac6]`
    (326).
  - Non-mode-1 branch: `b[106]!=0 && h[0xfb9e]>=251` increments `h[0xfac2]`
    (322), clears `b[106]`; at `>=5` logs + `0x1e07918(20)` + `0x1e521ce`;
    increments `h[0xfac4]` (324), proceeds when it wraps to 0 and
    `b[0xfe44]==1`, clears it. Modes 3/5 require `b[106]<=1`; compare
    `b[0x10f32]&1` with `b[0xf9ec]` (108), set `b[0xfe64]` (1252) on change;
    build 12 B type `161/2` or 26 B `161/1|2`. `0x1e1e412` clears `h[0xfb9e]`
    and sends 31 B `161/3` when `b[0xfe44]!=0, b[106]==0, b[0xfe60]&1`;
    USB subtype-7 path `0x1e1e618` sends 20 B `161/7`; fallback `0x1e1e800`
    sends `161` + payload; both increment `b[106]` and clear `b[0xfe60]`.
- `0x1e0fefe` (`btstack` entry, `0x1e0fefe..0x1e111c6`) is the host/protocol
  packet dispatcher (jump tables; fields `r5[7]`, `r5[12]`, `r5[13]`, command
  bytes 77/78/79, 155/6/12, etc.).
- **Setter and lifecycle of `b[0xf980+1220]` (`0xfe44`)** (verified):
  - Incoming host packets arrive as btstack event `0x400002` (tbb
    `0x1e0ff38` index 1 → handler `0x1e0ffb2`), which loads the packet
    pointer into `r5` (`r15 = 0xf980` at `0x1e0ff0a`). The handler first
    checks the echoed tag (`0x1e0eea8` vs
    `((b[r5+1]&0xF)<<8)|b[r5+0]`, `0x1e0ffb2..0x1e0ffc6`), then requires
    `((b[r5+7]&0xF)<<8)|b[r5+6] == 1` (`0x1e0ffcc..0x1e0ffda`), then
    dispatches subtype `b[r5+8]` via `tbh 0x1e0ffec` (indices 0..8 =
    subtype values 2..10).
  - **Subtype 4** (`b[r5+8]==4`, entry `0x1e102e6`) stores `b[r5+9]` and
    switches on `b[r5+12]`: `79` (`0x4f`) → `0x1e10838`, `78` → `0x1e10908`,
    `77` → `0x1e10304`. The `79` path builds/sends a response
    (`0x1e0eec6(5,0)`, `0x1e0ef74`, `0x1e3451c`) and then at
    `0x1e10872..0x1e10886` does
    `r0 = r15+1212 (0xfe3c); r1 = 1; b[r0+8] = r1` → **sets
    `b[0xfe44]=1`**, and clears dword `[0xfe3c]`, dword `[0xfe50]`,
    `b[0xfe48]`, `h[0xf980+580]`. Subtype-4 commands `77`/`78` just send
    responses (`78` also sets `b[0xfe58]` if payload
    `r4[2]==155 && r4[3]==6 && r5[4]==12`, where `r4=r5+16`).
  - **Clear paths:** subtype 6 (`b[r5+8]==6`, `0x1e103b4`) with
    `b[r5+12]==78 && b[r5+13]==0` reaches `0x1e104c2` which clears
    `b[0xfe44]=0`; btstack transport-reset paths also clear it at
    `0x1e10c6a`, `0x1e110a0`, and via the base-`0xfe3c` store at
    `0x1e110b6` (`b[r0+8]=r10`, `r0=r15+1212`), when `b[1396]==0` or
    `0x1e05fe0()==0`.
  - **Effect:** with `b[1220]!=0`, `joypadtask` takes its extended path at
    `0x1e1739c` (sets `b[1396]=1` at `0x1e173ac`, calls `0x1e0ef80`),
    the mouse builder switches to batched accumulation (`0x1e1d730`), and
    `0x1e1e096`/`0x1e1dd9c` forwards the batched 8-byte mouse record. This
    is a reachable host-triggered "app/extended report" mode, not dead
    code.

#### 4.12.4 Host app configuration protocol (BT/vendor HID class)

Vendor-verified from `btstack` loop `0x1e0fefe` (event `0x400002` ->
`0x1e0ffb2`, packet pointer `[event+4]`):
- **Packet gate**: `tag = ((b[1]&0xf)<<8)|b[0]` must equal 16-bit
  `b[0x11688..89]` (`0x1e0eea8()`); `((b[7]&0xf)<<8)|b[6] == 1`; subtype =
  `b[8]-2`; dispatch `tbh 0x1e0ffec` for subtypes 2..10 (tbb
  `0x1e0ff38` over `0x400001..0x400006`).
- **Subtypes/opcodes**:
  - 2 (`0x1e10000`): `b[12]=19` -> `0x1e10714`; `17` -> `0x1e107c8`;
    `1` -> state setup/copy `b[14]/b[15]`.
  - 4 (`0x1e102e6`): stores `b[9]` at `b[S+2536]`; opcode `b[12]`:
    `0x4f` (79) -> ack `0x1e10838`, sets `b[S+1220]` (`0xfe44`)=1 and
    clears `0xfe3c/0xfe48/0xfe50`; `0x4e` (78) -> `0x1e10908` (checks
    `b[pkt+18]==155`, `+3==6`, `b[pkt+4]==12`, sets `b[S+1240]=1`);
    `0x4d` (77) -> `0x1e10304`.
  - 6 (`0x1e103b4`): `b[12]==78 && b[13]==0` clears `b[0xfe44]`.
  - 5 (`0x1e1037a`) and 10 (`0x1e103ec`): state/config/describe commands.
  - 7/8/9 (`0x1e109c2`) secondary classes: `b[6]==77 && b[7]==0 &&
    (b[1]&0x20)` -> `tbh 0x1e109ee` on `b[8]-2`; `b[6]==78` -> `tbh
    0x1e10d90` on `b[8]>>4` (opcodes `0x03/0x11/0x21/0x94/0x95/0xa0`);
    `b[6]==79` with `b[8]&0xf0==0xa0` and `b[9]` in
    `{160,17,33,148,149,3,...}` -> `tbb 0x1e1106a` on `b[8]-2`.
- **Response framing**: `0x1e0eec6(cmd,len)` copies a template from
  `0x1e27d76` into `0x136c0`, writes tag low to `b[0]` and `(tag>>8)+0x20`
  to `b[1]`, optionally `b[9]=b[S+2536]`; length helper `0x1e0ef74`
  (payload+4); reflected CRC-32 with table `0x1e26658`, init/final
  complement (`0x1e0f444`), appended LE by `0x1e0f466`; `0x1e0ef80`
  builds a 19-byte tag-bearing report template; send `0x1e3451c(2, packet,
  len)` via `[0x1fcb4]`. No encryption/obfuscation; payloads travel in
  opaque 64-byte vendor reports (composite HID vendor page `0xFFF0` at
  `0x1e2fe7c`, IN `0x84`/OUT `0x04`; interrupt vs feature OUT unverified).
- Handlers perform no flash writes; only VM keys `0x5c`/`0x5d` are written
  elsewhere (`0x1e03f52`/`0x1e3404c`).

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

### Runtime/allocator bring-up cross-reference

Detailed decoding of the BR23 SDK allocator/stack-MMU runtime (`vmalloc_`,
`pmalloc`, `mmu_tlb` at `0x2c000`, `HEAP_BEGIN..HEAP_END`, `pvPortSwitch`
stack relocation) and the two pi32emu fixes needed for it (finding-16
post-increment halfword store decode; `TICK_DIV=100` tick compression) are in
`notes/08-sdk-target-bringup.md` § "SDK allocator / stack-MMU runtime" and
§ "Patched local `pi32emu`". Stock allocator layout: `v_mems.0/1/2`
`0xaf5c/0xaf60/0xae84`, `physics_mem` `0xaf64`, `stack_mem` `0xae90`,
`HEAP_BEGIN` `0xb228`, `HEAP_END` `0x2bdc0`, `mmu_tlb` `0x2c000` (0x1200),
`HEAP1_BEGIN/END` `0x2d200/0x2ff80`.

### Stage-1 clean-room implementation cross-reference

- Safety nets: `.g7_noinit` guard `g7_nv` (`0xd780..0xd7a8`, magic
  `0x67375001`, breadcrumbs, 3-boot crash-loop → ISP, stable clear at 300
  scans), early Home+Options combo right after `port_init()`, ISP entry in
  `.volatile_ram_code` at `0x020013e6` (`nvram_set_boot_state(2)` + PWR_CON
  soft reset), CDC `boot` command (reason 3). Guard sits before
  `HEAP_BEGIN=0xd7a8`.
- Read-only 24C64: `hw_iic_cfg[]` port `'C'` (PB4 SCL/PB6 SDA), 480 kHz,
  `hdrive=1`, `io_fn` off, master; uses SDK `cpu/br23/iic_hw.c` + bounded
  register waits; probe (START+0xA0+STOP, no data byte), 3-byte read at
  EEPROM `0x1840`, sentinel `{id<=0xc,0x6a,0xa6}`, on-demand 8 KiB dump; no
  I²C write path.
- USB CDC debug log: VID `0x3537` PID `0x01ab` (log-only), bcdUSB 0x0200,
  CDC at interface class, strings `GameSir` / `G7 Pro debug log` /
  `G7PRO000001`, `MSFT100` OS descriptor; SDK USB config/device/user_setup
  units + adapted `g7_cdc.c` (endpoint init once per reset, open-state reset);
  4 KiB ring + 96-byte lines, priority-5 `g7_log` task, bounded 128 B/flush,
  console `help/boot/reset/eeprom/dump`. Emulator skips SDK USB init via
  `-DG7_EMU_BUILD=1`; flashable image uses real USB path.
- Verified only in patched emulator so far (`scripts/g7.sh emu-test`, 4M
  steps, both normal and combo runs); live flash/EEPROM/USB enumeration
  pending user authorization and backup-hash check (`e158b1b4…bc16`).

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
- Input scan `0x1e08d00`: complete key1 (`0xf980+0x5d8`) and key2
  (`0xf980+0x5e4`) bit map, scan phase helper `0x1e08b92` (5 phases), P33 read
  helper `0x1e08b76`, pin pull-up setup and cleanup; power-on button log/flag
  handler `0x1e0c37a..0x1e0c454`.
- Confirmed (photographic + datasheet): MCU is QFN52 6x6 marked `XC1`
  (likely AC6354B-class AC635N), 8-pin AOS `4C57AN` is a MOSFET, no external
  flash visible, IMU LGA/QFN present below Share (§4.0).
- Explicit pin configuration sequence in §4.1 (register effects), P33/PR
  helper semantics (`0x1e07856/0x1e07878/0x1e078aa/0x1e078ce`) and the
  peripheral ownership map in §4.1.1: motor MCPWM pins/channels (PA0/PB0/PB7/
  PA9), RGB SPI1 pins (PC5/PC4/PC3, 6.7 MHz), PLED PA5, hjc723 UART2 PA3
  (470,588 baud, 4-byte CRC8 frames), I²C PB4/PB6 + 24C64 EEPROM + 13-entry
  IMU probe table, ADC slot pins/PB3/PB10/PC4/PA10/PA12/VBAT, PA6 pedestal,
  PA8 dock.
- hjc723 UART open `0x1e074b2` called from `0x1e0be38`; stick processing
  `0x1e0865e`/`ScanStickInit`; ADC read helper `0x1e08158`/ADC IRQ `0x1e53a90`
  with channel table `0x1e2ee1c`; I2C init/logs and qmi8658/lsm6ds error
  strings; MCPWM driver/logs and motor close `0x1e0ad08`; RGB SPI init/ISR
  `0x1e0be14`/`0x1e11c14`; PWM LED init `0x1e491ca`.
- VM/syscfg read/write `0x1e4933e`/`0x1e492b0` + boot item IDs; SDFILE paths
  and functions; `board_ac695x_demo.c` path and build date.
- USB device descriptor selector `0x1e00d6a` and all 6 VID/PID descriptors;
  USB report/HID/config descriptor selection (`0x1e037ce`, `0x1e038a2`,
  `0x1e03816`, `0x1e052d4`, `0x1e036a8`, `0x1e0524a`, `0x1e050d0`), per-flag
  interface/endpoint tables, composite 214 B set and `0x588` vendor-class
  quirk (§4.9).
- Mode-flag reset functions `0x1e016ec`/`0x1e024e4`/`0x1e024a0`, init
  `0x1e0c152..0x1e0c170`/`0x1e0c1d2`, mode-switch state machine
  `0x1e0f876..0x1e0fa66`, and `b[141]=b[146]` mode-name switch
  `0x1e0c2e0` (§4.9).
- GIP/XInput/HID log strings and handler regions (`0x1e017a8`, `0x1e02b18`,
  boot-RAM GIP code).
- Mode enum mapping (`0x1e0212c`) and USB PID↔mode correspondence (mode4
  1003/0158, mode5 1022, mode6 100a, mode8 6700, PID5437); complete report
  layouts for modes 4/5/6/8 and PID 0x5437 including hat tables, button bit
  masks and trigger/axis placement (§4.12.1).
- `b[141]==7` profile/telemetry/feature tail `0x1e59dd6..0x1e5a316`;
  composite packet builder `0x1e1dd9c` and state machine `0x1e1e096`
  (§4.12.3).

**Inferred / hypotheses (do not treat as facts):**
- hjc723 UART wire rate ≈500 kbaud (register/baud constant analysis, not
  measured); LY/RX inversion and stick center/span from code, not hardware.
- QMI8658 is the populated IMU (driver/probe table exists; a small LGA/QFN
  IMU is visible below Share in photo 2, marking illegible/not checked).
- Key1/key2 polarity (scan code `0x1e08d00`), physical IDs 7/8=L3/R3,
  14/15=View/Menu, extra slots 16..19=IDs 17/31/18/32, M key bit22 combos
  and key2 report-flag consumers are decoded (§4.2). Physical labels of
  IDs 16/17/18/31/32 and key2 PA11/PA2 switches remain inferred/open.
- 2.4G path active on controller vs shared/dongle code not distinguished.
- "Pad bytes after CRC" (`0x1e0ef74` returning `N+13`) framing interpretation.

**Open questions (see also prioritized next steps):**
- Power-on flag consumers (`b[S+0x5a8]` Share / `b[S+0x5a4]` PS) and boot
  combo windows (24G carrier, GIP sys-off gate, USB update/dinput boot
  combos, long-press mode-change combos) are decoded in §4.2; timer
  thresholds 3001/4001 tick wall-clock period unverified.
- Trigger filter adaptive slew/hold math in `0x1e167b4` (core 8-sample
  average + deadband decoded); exact stock out-of-range start/end scaling
  quirk; physical mapping of extra IDs 16/17/18/31/32 and key2 switches.
- Trigger ADC slot calibration fields; end-stop PR pin mapping.
- Actual populated IMU chip/address, EEPROM 24C64 and SCC/auth chip presence
  (none of their markings are visible in the three photos; needs rear-side
  photos or an I2C scan). MCU package is now confirmed QFN52 and 8-pin
  AOS `4C57AN` confirmed as power MOSFET, not flash/EEPROM (§4.0).
- Which physical LED groups map to SPI1 RGB vs PLED/PA5; player LED bit map.
- `h[320]` (`0xfc00`) writer (read ≥100 threshold; only unrelated G.726
  reference in app.dis).
- `0x1e1d998` 64 B tail offsets in PID5437/mode paths; `0x1e1dc26`/`0x1e1dbd2`
  filter internals; `0x1e1b7e4` curve/ramp math; `0x1e04a1c`/`0x1e049f0`
  transport; PID5437 64 B send path (`0x1e5b4de`/`0x1e5b33c`/`0x1e5b348`).
- Flash layout/partition offsets used by SDFILE/VM on G7 Pro (VM/BTIF/PRCT/
  cfg_tool); compare full-flash backup.
- Does controller firmware support 24G proprietary carrier or only BT to
  dongle; which code paths run on G7 Pro?

## 6. Prioritized next RE steps (pin map / drivers / HID table)

1. ~~Pin-map automation~~ — **done manually** (§4.1 register table + §4.1.1
   peripheral owners). Remaining automation (build `sdk.elf` + `sdkmatch.py`)
   is optional for naming SDK helpers.
2. **Key scan -> physical buttons (phases + bits decoded, labels mostly
   decoded)**: scan phases, key1/key2 map, power-on names, trigger virtual
   bits 12/13 (`0x1e16d6c`), trigger curve `0x1e16b6e`, key2 report-flag
   consumers, M key combos and the logical/remap mapping `0x1e1b7e4..` are
   decoded in §4.2/§4.4. Remaining: physical labels of extra IDs
   16/17/18/31/32 and key2 PA11/PA2 switches; validate active-high bits
   14-17 against hardware (or non-invasive debug log); finish trigger filter
   slew/hold math.
3. **Trace trigger + stick data path**: ADC IRQ `0x1e53a90` -> slot stores ->
   `0x1e08d00` trigger/stick fields -> HID report. Sticks are hjc723 UART2 on
   PA3 (4-byte CRC8 frames); triggers use ADC slots PB3/PB10/PC4/PA10/PA12
   (confirm mapping on hardware).
4. **IMU / I2C / SCC**: I²C pins PB4/PB6 and 13-entry probe dispatcher
   `0x1e0a046` decoded (§4.1.1); read the actual chip ID from a live unit if
   possible (debug UART or non-invasive I2C scan), and check SCC presence.
5. ~~HID descriptor/mode table~~ — **done** (§4.9): request handler
   `0x1e037ce`, report/HID/config selection, interface/endpoint tables and all
   mode-flag reset/name paths mapped. Remaining: confirm with live
   `lsusb`/`hidraw` descriptors in each mode and resolve the `0x420` HID-desc
   selector swap.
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
| input scan | `0x1e08d00` | key1 `0xf980+0x5d8`, key2 `0xf980+0x5e4`; §4.2 bit map |
| key scan helpers | `0x1e08b76`, `0x1e08b92` | P33 PR_IN bit read / 5-phase scan-line config |
| PR pin helpers | `0x1e07856`, `0x1e07878`, `0x1e078aa`, `0x1e078ce` | R3_PR_DIR / PU / PD-clear / DIE |
| board pin init | `0x1e0beaa..0x1e0c0b8` | explicit port pin table in §4.1 |
| peripheral owners | §4.1.1 | MCPWM motors, SPI1 RGB, PLED, UART2 sticks, I²C PB4/PB6, ADC slots, PA6 pedestal, PA8 dock |
| power-on key log | `0x1e0c37a..0x1e0c454` | `power on <name> press` bits/flags |
| stick processing | `0x1e0865e` | `ScanStickInit` `0x1e08740`; hjc723 ISR `0x1e56846` |
| hjc723 UART open | `0x1e074b2` (call at `0x1e0be80`) | UART2 RX PA3, 470,588 baud; strings `0x1e28c87`/`0x1e2932f` |
| ADC read / IRQ | `0x1e08158` / boot-RAM `0x1e53a90` (RAM `0x19cc`) | channel table `0x1e2ee1c`; slots PB3/PB10/PC4/PA10/PA12 |
| I2C init / read | `0x1e07ffa` / `0x1e093ae`.. | PB4 SCL/PB6 SDA, 480 kHz; EEPROM 24C64 |
| IMU probe/errors | `0x1e0a046`, table `0x1e0a06e` | qmi8658/lsm6ds + 13-entry probe table |
| MCPWM driver | `0x1e07a00` (RGB staging), `0x1e07ad2`, `0x1e07b88`, `0x1e07f16` | motors PA0/PB0/PB7/PA9; close `0x1e0acf0`/`0x1e0ad08` |
| RGB SPI init / ISR | `0x1e0be14` / `0x1e11c14` | SPI1 `0x1e1d00`; PC5 MOSI/PC4 CLK/PC3 MISO |
| PWM LED init | `0x1e491ca` | `JL_PLED 0x1e5200`, PA5; `0x1e0ad80` = PMU LDO15 init |
| VM read / write | `0x1e4933e` / `0x1e492b0` | item IDs, backend tables `0x1e4a5fc..` |
| SDFILE paths | `0x1e49504`, `0x1e49624`, `0x1e49716` | BTIF / cfg_tool |
| USB descriptor select | `0x1e00d6a` | 6 device descriptors, PIDs 5437/1022/1003/0158/100a/6700 |
| USB request/desc handlers | `0x1e037ce`, `0x1e038a2`, `0x1e03816`, `0x1e052d4`, `0x1e036a8`, `0x1e0524a`, `0x1e050d0` | report/HID/config selection, interface blocks (§4.9) |
| USB mode resets | `0x1e016ec`, `0x1e024e4`, `0x1e024a0`; init `0x1e0c152..0x1e0c1d2`; switch `0x1e0f876..0x1e0fa66` | mode flags ↔ PIDs (§4.9) |
| mode-name switch | `0x1e0c2e0` (`tbb 0x1e0c2e8`) | `b[141]=b[146]` 0..7 names |
| report tail (`b[141]==7`) | `0x1e59dd6..0x1e5a316` | 19 B / 12 B pending, pending flags |
| composite builder/state | `0x1e1dd9c`, `0x1e1e096` | header H=0x146a8, tail types 161/162/163 (§4.12.3) |
| SDP records | `0x1e3004c`, `0x1e3013c`, `0x1e3022c`, `0x1e3031c` | HORIPAD STEAM / Xbox BT / Game Pair / G7 Pro |
| GIP/XInput handlers | `0x1e017a8`, `0x1e02b18`; boot-RAM code xrefs `0x1e540fa`.. | strings/logs |
| 2.4G strings | refs `0x1e0d6ec`, `0x1e1050a`, `0x1e0c48c`, `0x1e17826` | 24g mode/L2CAP/sleep |

*End of note 07.*
