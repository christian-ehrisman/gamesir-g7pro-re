# SDK-backed target bring-up (GameSir G7 Pro / BR23)

Status: `impl/g7pro-fw` cross-builds with the native macOS pi32v2 clang 23.1.7
toolchain and links clean-room startup/glue code against the prebuilt
`fw-AC63_BT_SDK` LLVM bitcode archives (`cpu/br23/liba/{system,cpu,btctrler,
btstack,update,crypto_toolbox_Osize}.a`). The real SDK HID config units
(`apps/hid/config/*.c`) and `cpu/br23/adc_api.c` are compiled with the same
toolchain; `make bt-link-check` proves the full `btstack_init` +
`btctrler_task`/`hci_controller_init` stack links and fits the app slot (see
notes/09-course-corrections.md).
With a locally patched `pi32emu` (see below) the image boots through `_start` →
CRT → `main`/`os_init`/`g7_setup_arch` → `task_create(app_core)` → `os_start`
into the full interrupt-driven FreeRTOS scheduler: tick IRQ 3, deferred
`swi 0` soft IRQ 60, `vPortMMUSWHandler`/`pvPortSwitch` context switches,
`sys_timer_task`, `g7_app_core_task` and IDLE0 all execute cleanly over 2M
emulated steps with no traps. Board bring-up now also initializes the
stock-matched PA5 PLED path and the 5-phase key-matrix scan; `g7_app_core_task`
scans keys once per OS tick, debounces them and toggles the PLED heartbeat
every 100 scans (verified in the same emulator runs).

## Build

```sh
scripts/g7.sh build          # = make -C impl/g7pro-fw fw
scripts/g7.sh test           # host ASan/UBSan suite
scripts/g7.sh emu-test       # build emu image + pi32emu smoke assertions
scripts/g7.sh bt-link-check  # link full btstack/btctrler stack, check size
scripts/g7.sh pack           # pack build/g7pro.bin into stock slot B
scripts/g7.sh image-check    # stock verify + byte-identical roundtrip + pack + verify
cd impl/g7pro-fw && make emu-fw   # build/g7pro-emu.elf for pi32emu
```

`fw` links:

- clean-room objects: `src/target/{startup.S,crt_init.c,sdk_glue.c,sdk_stubs.c,sdk_wraps.c,app_main.c,board.c}`
  and the host-tested core modules `src/core/g7_*.c`
- real SDK units compiled from `fw-AC63_BT_SDK`: the 8
  `apps/hid/config/*.c` files (`build/sdkcfg/*.o`) and
  `cpu/br23/adc_api.c`. Config uses the defines/includes from
  `apps/hid/board/br23/Makefile` plus
  `toolchains/jl-toolchain-linux/pi32v2/include`; clang 23 needs
  `-Wno-implicit-int -Wno-incompatible-pointer-types` and
  `_ABS(x)=__builtin_abs(x)` for `adc_api.c`.
- `cpu/br23/liba/system.a`, `cpu.a`, `btctrler.a`, `btstack.a`, `update.a`,
  `crypto_toolbox_Osize.a`, and
  `toolchains/jl-toolchain/pi32v2/lib/clang/23/lib/pi32v2/libclang_rt.builtins.a`.
  **Order matters:** `btctrler.a` must precede `btstack.a` so its weak
  `ll_generate_dh_key`/`ll_read_local_p256_public_key` in `ll_keys.c.o`
  satisfy references before `btstack.a`'s strong `mesh_hci.c.o` is pulled in.
- linker script `ld/br23-g7pro.ld` (section layout from SDK `cpu/br23/sdk.ld`,
  Apache-2.0), `--gc-sections --strip-debug --wrap=request_irq --wrap=xTaskCreate`.

Current ELF layout (`pi32v2-size`: text 46,752 / data 840 / bss 30,696;
`build/g7pro.bin` 47,592 bytes, sha256
`5c135e4e913f47384b5a864cbefd5ae3e3b0dd742e9a30089ba6874d485bad2a`;
`emu-fw` text 46,944 / data 840 / bss 30,696):

| section | size | VMA | LMA / notes |
|---|---:|---|---|
| `.text` | `0x5784` | `0x01e000c0` | XIP app slot, stock entry |
| `.ram_code` | `0x36f0` | `0x02000000` alias | loaded from `0x01e05844`; copied to physical SRAM `0x0` |
| `.data` | `0x2d0` | `0x36f0` | loaded from `0x01e08f30` |
| `.irq_stack` | `0x848` | `0x39c0` | `stack_magic`, 0x800 supervisor stack `0x39d0..0x41d0` (`_cpu0_sstack_end`), `stack_magic0`, `boot_info` `0x41e0` |
| `.bss` | `0x47a0` | `0x4220..0x89c0` | zeroed by CRT; `irq_lock_cnt` at `0x4220`, `sys_timer_sem` `0x4294`; key-scan exports at `0x48a8..0x48bc` |
| `.mmu_tlb` | `0x1200` | `0x2c000` | `ram1`, NOLOAD |
| heap | `0x89c0..0x2bdc0` | ~142 KiB | ends before IRQ/MaskROM area |

`pi32v2-size` reports text 46,752, data 840, bss 30,696; `build/g7pro.bin` is
47,592 bytes, sha256
`5c135e4e913f47384b5a864cbefd5ae3e3b0dd742e9a30089ba6874d485bad2a`.
Earlier bring-up commit `c423f3e` was smaller (text 36,468, bin 37,188 B
sha256 `bbc4f2c8…`); growth is the compiled SDK config + `adc_api` units.

(`build/g7pro-emu.elf` adds `libc_shim.c`: text 46,944, data 840, bss 30,696.
Current key-scan exports: `g7_key1_raw=0x4c20`, `g7_key2_raw=0x4c24`,
`g7_key1_changed=0x4c28`, `g7_key1_logical=0x4c2c`,
`g7_key_scan_count=0x4c30`, `g7_pled_state=0x4c34`; `xTickCount=0x3a04`,
`highCurrentTCB=0x3a0c`, `CurrentTCB=0x3a10`, `irq_lock_cnt=0x4320`,
`g7_app_core_task=0x01e06f98`.)

## Startup / CRT / IRQ contract

Stock v2.55 startup (`0x1e000c0`) was used as the boot contract:

1. `_start` (`src/target/startup.S`): `cli`, preserve UBOOT `boot_info` in `r0`,
   set `sp=ssp=_cpu0_sstack_end`, clear `icfg[9:8]` (`& 0xfffffcff`), call
   `g7_crt_entry`.
2. `g7_crt_entry` (`src/target/crt_init.c`) copies `.ram_code` to physical
   SRAM `0x0`, copies `.data`, zeroes `.bss`/`.bss1`, stores the UBOOT arg in
   `g7_uboot_arg`, calls SDK `boot_info_init(boot_arg)` if non-zero, then
   `main()`.
3. `main` (`src/target/app_main.c`) calls `wdt_close`, `os_init`,
   `g7_setup_arch`, `task_create(g7_app_core_task, NULL, "app_core")`,
   `os_start()`, and falls into an `idle` loop.

`g7_setup_arch` order matches stock:

1. `memory_init`; fill `stack_magic`/`stack_magic0`; `wdt_close`; `port_init`.
2. Clock: `clk_init_osc_ldos(3)`, `clk_init_osc_cap(0x0a,0x0a)`,
   `clk_voltage_init(ADAPTIVE, SYSDVDD_126V, LDO15, VDC13_140V)`,
   `clk_early_init(PLL_BT_OSC, 24 MHz, 96 MHz)`.
3. `tick_timer_init`; `request_irq(0, prio 2, exception_irq_handler, 0)` and
   `request_irq(1, prio 2, exception_irq_handler, 0)`; `sys_timer_init`;
   `__crc16_mutex_init`.
4. `power_init(&g7_power_param)` (BR23 SDK HID-demo defaults; provisional until
   measured on the unit). This ordering matters because `sys_timer_init`
   initializes `usr_timer_head` before `power_init` adds timers.
5. `g7_irq_global_enable()`: `cli`, `q32DSP(0)->IPMASK [0x10f1a8] = 0`, read
   `icfg`, OR `0x300` (open the bit-9 `sti` gate and bit-8 second gate), write
   `icfg`, `csync`, `sti`. Stock `_start` clears `icfg[9:8]` and never writes
   it again in the app, yet stock runs IRQs; the exact stock/hardware reason
   for that discrepancy is still open. Opening both gates explicitly is the
   measured-correct requirement from hwtest app2/app3.

## SDK LTO glue (`src/target/sdk_glue.c`)

The prebuilt archives are LLVM bitcode; `system.a`/`cpu.a`/`btctrler.a`/
`btstack.a` expect symbols that the SDK board/app framework normally supplies.
The real SDK config units (`build/sdkcfg/lib_*_config.o`, `log_config.o`) now
provide config constants and log-tag symbols; `sdk_glue.c` keeps only the
G7 Pro-specific definitions no SDK config unit supplies:

- `btif_table[]`: `{102,6}`, `{110,6}`, `{0,0}` (MAC / freq offset).
- `task_info_table[]`: `app_core` (1, 1024/128), `sys_event` (7, 256/0),
  `btctrler` (4, 512/256), `btencry` (1, 512/128), `btstack` (3, 768/256),
  `systimer` (7, 128/0), terminator. `task_create` looks up stack/prio here.
- `low_power_param` ABI struct in `app_main.c` (SDK HID demo defaults;
  provisional until measured on the unit).
- Remaining constants not defined by apps/hid/config units
  (`vm_max_size_config=16 KiB`, `VIRFAT_FLASH_ENABLE=0`) and hooks
  `cpu_assert_debug`, `is_pwm_led_on`, `chg_reg_get`, `eSystemConfirmStopStatus`.
- `sdk_stubs.c`: app-level stubs `app_load_common_code`, `update_result_get`,
  `__BT_UPDATA_JUMP`, plus weak `ble_profile_loop` (weak-undefined branch to
  address 0 is out of range from code0; Stage 2 app loop can override).

## Verified ABI facts

- `task_create` source signature is the SDK 3-arg `(task, p, name)` from
  `include_lib/system/task.h`. Because every linked call site passes
  `p == NULL`, LTO dead-argument-eliminates `p` and emits the internal body at
  `0x1e00c2e` as 2-arg `(task r0, name r1)`, then rewrites call sites to match
  (e.g. `main` at `0x1e04650` loads `r0=g7_app_core_task`, `r1="app_core"`).
  The body compares `r1` against `task_info_table` names, then calls
  `xTaskCreate(r0=task, r1=name, r2=stack, r3=0, [sp]=prio, [sp+4]=handle)`.
  Keep the 3-arg source prototype/call; do not hand-declare 2 args.
- BR23 PC/address width is 25 bits (`& 0x01ffffff`). `.ram_code` is linked at
  the alias `0x02000000` but loaded/executed at physical `0x0`. The SDK stores
  pointers into `.ram_code` (e.g. idle task `prvIdleTask` at `0x02002278`,
  timer IRQ handler) in hardware/RTOS structures. `src/target/sdk_wraps.c`
  (`--wrap=request_irq`, `--wrap=xTaskCreate`) masks `0x02xxxxxx → 0x00xxxxxx`
  before forwarding to the real SDK functions. Calls from physical
  `.ram_code` to XIP sign-extend to `0xffe0xxxx` and must be masked to
  `0x01e0xxxx`.
- `syscfg_vm_init` and `syscfg_btif_init` are linked from `.syscfg.*.ops` but
  are **not called** by the current boot path. No flash-write or VM/BTIF code
  runs during bring-up; preserving VM/BTIF/key_mac remains a requirement for
  any future syscfg enablement.

## BR23 interrupt controller / tick timer model

Authoritative pi32 semantics: `third_party/pi32v2-toolchain-macos/crates/pi32v2-isa/isa/pi32v2.isa.json`,
`crates/pi32v2-dis/src/stream.rs`, `crates/pi32v2-isa/src/{exec,semexec}.rs`;
hardware measurements in `cache/pi32v2-isa-ref/tools/hwtest/app/advanced-platform.S`
and `docs/ISA.md`; working reference in `cache/fm1-emu`.

`q32DSP` base `0x10f000`:

- `TTMR_CON = 0x10f0ec`, `TTMR_CNT = 0x10f0f0`, `TTMR_PRD = 0x10f0f4`.
  `TTMR_CON` bit0 enables and counts from 0→1; bit6 write-1 clears pending;
  readback has pending in bit7. `TTMR_CNT` write restarts.
- Per-source enable/priority nibble words `0x10f100..0x10f17f` (ICFG00..31:
  32 words / 256 nibbles; IRQ 0..63 use words 0..7, nibble
  `(irq & 7) * 4`, value `1 | (priority << 1)`).
- Pending status `IPND0..7 = 0x10f180..0x10f19c` (read-only);
  `ILAT_SET = 0x10f1a0` (OR-in), `ILAT_CLR = 0x10f1a4` (AND-NOT; reads back 0);
  `IPMASK = 0x10f1a8`.
- Handler table `0x2bf00 + irq*4`, max IRQ 63. SDK `request_irq`
  (`0x01e00366`) stores handler and the nibble above.
- `swi imm` does **not** vector directly: it sets a software-pending ILAT bit
  (`IRQ_SOFT0..3_IDX = 60..63`, `swi` operand 3 bits `hw0 & 7`). The interrupt
  controller delivers IRQ 60 as a normal ISR; stock `OS_ClrPending` clears
  `ILAT` bit 0 via `[0x10f1a4] = 1`.
- Global gates: delivery requires `(icfg & 0x300) == 0x300` and
  `IPMASK != 6`; pending requests are retained through masks.
- Priority: higher numeric priority preempts lower (`prio > active_prio`) only
  when both gates are open and no conditional/repeat/delay context; equal or
  lower is deferred. Active priority is encoded as bitmask `1 << prio` in the
  low byte of `icfg` ORed over active levels (prio 0→`0x01`, 1→`0x02`,
  3→`0x08`, 7→`0x80`). Initial/reference `icfg = 0x01090700`.
- HW IRQ entry from user mode: saves `usp=sp`, sets `sp=ssp`, enters
  supervisor; from supervisor stays on the same stack; sets `RETI`, clears
  `icfg` bit 8 while preserving bit 9, saves previous gate8 per level; sets
  active priority. `rti` pops the level and restores gate8; if the interrupted
  context was user, `ssp=sp; sp=usp; user=true`; otherwise stays supervisor.
  `rti` with no level enters user mode (`ssp=sp; sp=usp; user=true`), used for
  FreeRTOS first-task launch.
- `cli` clears `icfg` bit 9; `sti` sets bit 9; `cli.r` returns old `icfg`;
  `sti.r` takes bit 9 from operand preserving other bits.
- `local_irq_disable` (`0x02001430`): `cli; [0x10f1a8]=6; lockcnt[irq_lock_cnt]++; csync; sti`.
  `local_irq_enable` (`0x0200144c`): decrement lockcnt; if zero `[0x10f1a8]=0`
  (no `sti`).
- `vPortSetupTimerInterrupt` (`0x01e01e28`): `request_irq(3, 1, handler=0x01e01ea0, 0)`;
  `TTMR_CNT=0`, `TTMR_PRD=clk/100-1` (959999 at 96 MHz), `TTMR_CON=0x41`.
- `xPortSysTickHandler` (`0x01e01ea0`): save `{psr, reti}` and
  `{rets, r3-r0}`; increment tick counters; ack `TTMR_CON |= 0x40`;
  `xTaskIncrementTick`; if switch needed `local_irq_disable; csync;
  xTaskSwitchContext`; compare `highCurrentTCB` vs `CurrentTCB` (addresses are
  link-dependent), if differ `swi 0`; `local_irq_enable`; restore; `rti`.
  Tick priority 1 vs soft IRQ priority 0: the `swi 0` issued inside the tick
  handler is deferred until tick's `rti` restores the gates, then IRQ 60 runs
  immediately before the interrupted task instruction.
- `xPortStartScheduler` (`0x01e01d8c`) launches first task via `sp=r4` then
  frame pop then `sti; rti`. `vPortMMUSWHandler` at `0x02001468` (physical
  `0x1468`), `pvPortSwitch` at `0x0200149e` (physical `0x149e`).

### Special-register stack lists (`semext.rs`)

Vendor clang emits 2-byte short special-register stack transfers in every
interrupt prologue/epilogue: `0x0490..0x04bf` are `{...} = [sp++]` pops and
`0x04c0..0x04ff` are `[--sp] = {...}` pushes; the low six bits are the list
bitmap for sr0..sr5 = `reti, rete, retx, rets, sr4, psr`. Spec only documents
`{psr, rets, reti}` (`0x04a9`/`0x04e9`). Push stores the printed descending
list (lowest-numbered register at lowest address); pop reads ascending.
Pushing `psr` stores its old value then clears its low 4 flag bits (measured
hardware behavior). Encodings actually present in our ELF: `e1 04`
`[--sp] = {psr, reti}` (x3), `a1 04` `{psr, reti} = [sp++]` (x2), `e9 04`/
`a9 04` `{psr, rets, reti}` push/pop.

## Patched local `pi32emu` (IRQ/tick + P33/GPIO key model)

Upstream baseline: `f672701` ("Restructure the README, and pin the sweep counts
it had wrong"). Local patch saved at `probes/pi32emu-br23-irq.patch` (modified
files: `crates/pi32v2-emu/src/{lib.rs,regs.rs,semext.rs,elf.rs,tests.rs}` and
`crates/pi32v2-emu-cli/src/main.rs`; 6 files, +1255/-3 lines).

Apply/build:

```sh
git clone <pi32emu> cache/pi32emu-src    # or use existing checkout
git -C cache/pi32emu-src checkout f672701
git -C cache/pi32emu-src apply /Users/christian/re/probes/pi32emu-br23-irq.patch
cd cache/pi32emu-src
RUSTC=/opt/homebrew/Cellar/rust/1.100.1/bin/rustc \
  /opt/homebrew/Cellar/rust/1.100.1/bin/cargo build --release -p pi32v2-emu-cli
RUSTC=/opt/homebrew/Cellar/rust/1.100.1/bin/rustc \
  /opt/homebrew/Cellar/rust/1.100.1/bin/cargo test -p pi32v2-emu --lib   # 97 passed
```

What the patch adds:

- IRQ/tick state (`icfg` derived bits, `ipmask`, `ilat`, `pending`,
  `irq_levels`, `tick_ctl`/`tick_pending`, `irqs_taken`) and `take_irq()`;
  MMIO read/write for TTMR, ICFG bank, IPND, ILAT, IPMASK; SWI/CLI/STI/RTI;
  user/supervisor stack switch and gate8 save/restore on entry/`rti`
  (`lib.rs`).
- Special-register offsets `RETE=0x104`, `RETX=0x108`, `SR4=0x110` alongside
  `RETI`, `RETS`, `PSR`, `ICFG`, `USP`, `SSP` (`regs.rs`).
- `special_stack_list()` for the short special-register stack-list encodings,
  with push/`psr` flag-clear semantics (`semext.rs`); tried after `stack_list`
  for group 0.
- ELF LMA loading (`elf.rs`) and `--regs` diagnostics extended with
  `usp/ssp/icfg/ipmask/ilat/pending/irqs/tick` (CLI `--regs`).
- Local BR23 P33 SPI-bridge and GPIO input model (`lib.rs`): 3-byte P33
  frames on `SPI_DAT`/`SPI_CON` (`0x1e3e0c`/`0x1e3e08`; read `0x80`, write
  `0x00`, OR `0x20`, AND `0x40`, XOR `0x60`; CON bit4 self-clearing trigger,
  bit1 ready=0; frame resets on bit0 edges), 256-byte register file keyed by
  low address byte, computed `R3_PR_IN` (`0x98`) from PR0/PR1 keys, driven
  rows and P33 pulls, and computed `PORTA..D.IN` (`0x1e5004/44/84/c4`) from
  output latches, direct key-pin injection and matrix rows/columns.
- CLI `--key1 <hex>` / `--key2 <hex>` inject raw stock key1/key2 scan words
  (bit=1 pressed) into the pin model; `--regs` prints P33 `pr_in/pr_dir/.../clk`.
- 4 new lib unit tests for the GPIO/P33 model (97 total with the IRQ/tick and
  special-stack tests).
- Earlier local-only fixes also carried in the same patch: derived immediate
  precedence, derived stack ops, indexed-word shift-add, memory
  `bitset`/`bitclr`, SPI0 fake flash shim, Timer0 pending shim, `0x101000`
  clock-ready shim, PC masking for `0xfe00_0000`/`0x0200_0000`, `--grow`.

The stock binaries in `toolchains/pi32v2/` lack these fixes; use
`cache/pi32emu-src/target/release/pi32emu` for firmware verification.

## Board bring-up: PA5 PLED (`src/target/board.c`)

The first stock-matched board peripheral is the PA5 PLED (status LED). With
LTO the three helpers are inlined into `g7_app_core_task`.

- `g7_board_pled_init()` follows stock `pwm_led_init()` for a single-IO LED
  (`0x1e491ca..0x1e49242`):
  1. `JL_PLED` (`0x1e5200`): `CON0 &= ~0x3` (disable PWM/breathe), then
     `CON0..CON3 = 0`; `CON3 |= 0x10` (output logic), `CON3 |= 0x40`
     (clear pending) → `CON3 = 0x50`.
  2. `P33_CON_SET(P3_CLK_CON0=0xa6, start=0, len=2, data=2)` selects
     BTOSC 24 MHz (SDK `p33_tx_1byte`/SPI helper path, already used by clock
     init).
  3. PA5 via SDK `gpio_set_pull_up/down/die` = 1, `gpio_set_output_value` = 1,
     `gpio_set_direction` = 0 (output), matching stock `led_pin_set_enable`.
- `g7_board_pled_set(on)` calls SDK `gpio_write(PA5, on)`.
- `g7_app_core_task` calls `g7_board_init()`, drives PA5 high, then loops:
  run one key scan, update debounce/logical exports, toggle the PLED state
  every 100 scans, and `os_time_dly(1)`. With one scan per 10 ms tick the
  PLED toggles every 100 ticks (~1 Hz); the scan/PLED sequence is described
  in the next section.
- `CON0..CON3` are **word indices** (`0..3`) on a `volatile uint32_t *`. An
  initial build used byte offsets (`4/8/12`) and wrote `0x1e5210/20/30`;
  emulator memory readback caught it. Corrected code zeroes
  `0x1e5200..0x1e520c` and ORs `0x1e520c` with `0x10` then `0x40`.

Verified in patched `pi32emu` (`build/g7pro-emu.elf`, `--grow`):

- PLED `0x1e5200`: `CON0..CON2 = 0`, `CON3 = 0x50`.
- PORTA `0x1e5000`: `DIE/PU/PD = 0x20` (PA5), `DIR = 0`, `IN = 0`; `OUT`
  bit5 toggles on schedule:
  - 220k steps, `xTickCount=0x9f` (159): `OUT=0x00` (low)
  - 320k steps, `xTickCount=0x104` (260): `OUT=0x20` (high)
  - 420k steps, `xTickCount=0x169` (361): `OUT=0x00` (low)
  - 520k steps, `xTickCount=0x1cf` (463): `OUT=0x20` (high)
  - 1M steps, `xTickCount=0x3b4` (948): `OUT=0x00` (low)
  - 2M steps, `xTickCount=0x7a9` (1961): `OUT=0x00` (low)
- Toggle phase matches `g7_app_core_task`'s `os_time_dly(100)` pairs (low
  during ticks ~106..205, 306..405, ..., high during 206..305, 406..505, ...).
- No traps at 220k/300k/320k/420k/520k/1M/2M steps. `0x1e5200` is plain
  memory in the emulator (PLED peripheral itself is not modeled), so readback
  verifies store order/values only; physical LED brightness/waveform and live
  pin confirmation remain untested on hardware. The key-scan loop now
  restores PA5 via `g7_pled_apply_pin()` after each scan; `g7_pled_state`
  flips at scan counts 100/200/300 (observed: 156 → 0, 228+ → 1, no traps).

## Key-scan bring-up (`src/core/g7_keys.c`, `src/target/board.c`)

The stock scanner (`0x1e08d00`) and init (`0x1e0beaa..0x1e0c0b8`) are mapped
in `notes/07-stock-firmware-re-map.md` §4.1/§4.2. Our clean-room split:

- `g7_keys_decode_scan()` (`include/g7_keys.h`, host-tested) takes a snapshot
  of the pre-phase direct pins (`PA15/PR0/PB2/PB1/PB11`), five phase snapshots
  (`PB8`, `PA4`, `PA5`, `PA7`, `PA13` driven low in turn), key2
  (`PA11/PA2`), and the virtual `extra_bit28` term. Each mask bit is 1 for a
  pin reading HIGH; the decoder applies the stock polarities to produce raw
  key1/key2 words. Tests cover idle, every matrix/pre-phase bit in isolation,
  key2 bits, extra bit28, all-pressed `key1=0x717FCFFF`/`key2=0x3`, and
  unused bits staying zero (126 checks).
- Target driver (`src/target/board.c`): direct port bit ops for the 5 phases
  matching stock (row low, other rows analog/no-pull, `PA13` phase-5 select,
  `delay(20)` per phase, `delay(200)` prologue), pre-phase reads, temporary
  pull-ups `PC0/PB9/PC7`, P33 `PR0/PR1` init/reads through SDK
  `P33_CON_SET`/`p33_rx_1byte` (`R3_PR_DIR/PU/PD/DIE`, `R3_PR_IN`),
  cleanup (column pull-ups off, `PA13` low), then PA5 PLED restore before
  calling the decoder. `g7_app_core_task` exports raw key1/key2, debounce
  `changed`, logical mask (`g7_keys_logical_mask`), scan count and PLED state
  as global rodata/bss words for emulator memory dumps.
- Emulator model (patched `pi32emu`, above): `--key1/--key2` inject raw scan
  words; the model computes pin levels with stock polarity and drives P33
  `PR_IN`/GPIO `IN`, so round-tripping injection through our scanner and
  decoder exercises the same paths stock uses.

Verified in patched `pi32emu` at 1M steps (`--grow`, exit 0, no traps):

| injection | raw key1 | raw key2 | logical mask | P33 `pr_in` |
|---|---|---|---|---|
| `--key1 0 --key2 0` | `0x00000000` | `0x0` | `0x00000000` | `0x02` |
| `--key1 0x717FCFFF --key2 0x3` | `0x717FCFFF` | `0x3` | `0xC00FFFFF` | `0x03` |

- Per-bit sweep of defined key1 bits (0..11, 14..22, 24, 28..30) and key2
  bits 0/1 each round-trips to the injected bit exactly; bit 12 is virtual
  (trigger full-press, not from a pin), as expected.
- P33 init readback: `pr_dir=0x03`, `pr_die=0x03`, `pr_pu=0x03`, `pr_pd=0x00`,
  `clk=0x02` (`P3_CLK_CON0` BTOSC 24 MHz); P33 CON/DAT frames verified by
  GPIO/P33 unit tests and by PR0/PR1 key round-trips.
- MMIO trace over 300k steps confirms the direct port writes for pin init,
  phase drive (`PB8/PA4/PA5/PA7/PA13`), column pull-up enable/disable,
  SDK GPIO PLED restore and the `gpio_set_*`/`p33_*` SDK calls.
- Debounce: after the 10-scan settle window the all-pressed run emits
  logical mask `0xC00FFFFF` with `changed=0`; `g7_key_scan_count` advances
  continuously and `g7_pled_state` toggles at counts 100 and 200.

Hardware caveat remains: the emulator injection uses the stock decoder's
polarity (PA15/PR0/PB2/PB1 high = pressed bit, PB11 low = pressed bit), while
stock configures those pins as pull-up inputs; physical polarity/wiring still
needs live-unit confirmation.

### Emulator smoke test (current)

`src/target/libc_shim.c` (providing memory/string helpers plus no-op
`sfc_resume`) is linked only into `build/g7pro-emu.elf`; flashable `g7pro.elf`
keeps the MaskROM stubs via `PROVIDE()` in the linker script.

Automated smoke (recommended):

```sh
scripts/g7.sh emu-test     # or: make -C impl/g7pro-fw emu-test
```

`tools/emu_smoke.py` reads symbol addresses with `pi32v2-nm`, runs patched
`cache/pi32emu-src/target/release/pi32emu` at 1M steps with
`--key1 0x717fcfff --key2 0x3`, and asserts: exit 0/no trap, `irqs > 0`,
`xTickCount >= 100`, raw key words match injection, scan count > 0, debounced
logical mask non-zero, PLED heartbeat matches `scans // 100` parity. Latest
run: `ticks=849, irqs=941, scans=257, logical=0xc00fffff, PLED=1`.

Manual run (addresses are resolved from the current ELF, see fields above):

```sh
./cache/pi32emu-src/target/release/pi32emu impl/g7pro-fw/build/g7pro-emu.elf \
    --steps 1000000 --grow --regs --key1 0x717FCFFF --key2 0x3 \
    --mem 0x3a04:0x10 --mem 0x4c20:0x18 --mem 0x1e5000:0x20 \
    --mem 0x1e5200:0x10 --mem 0x1e3e00:0x10
```

Observed clean runs after board bring-up (no traps):

- **300k steps**: 248 IRQs, `icfg=0x01090500` (sampled inside
  `local_irq_disable` at `pc=0x1438`), `ipmask=0`, `ilat=0`, `pending=0`,
  `tick=0x1 pending=false`, `xTickCount=0xef` (239), user idle stack
  (`sp=0x20158c`, `usp=0x201590`,
  `CurrentTCB == highCurrentTCB == 0x20f1b0`), PLED `CON3=0x50`, PA5 high
  (`PORTA.OUT=0x20`).
- **1M steps**: 951 `xPortSysTickHandler` entries; 20 `vPortMMUSWHandler`
  (`0x1468`) + 20 `pvPortSwitch` entries (`0x149e`) = 20 context switches;
  first `g7_app_core_task` at trace line 62767; its alternating
  `os_time_dly(100)` calls occur at lines 62934, 163247, 263005, 362721,
  462490, 562204, 661975, 761662, 861453, 961143 (~100 ticks / ~99.8k steps
  apart), confirming delayed wakeups through the tick/switch path; 971 IRQs,
  `xTickCount=0x3b4` (948), PLED `CON3=0x50`, PA5 low, sampled in
  `local_irq_disable` (`pc=0x2d96`, `ipmask=6`).
- **2M steps**: 2004 IRQs, `xTickCount=0x7a9` (1961), no trap, `pc=0x23b6`,
  `ipmask=0`, PLED `CON3=0x50`, PA5 low (`PORTA.OUT=0x00`).
- First tick sequence verified in trace: first `xPortSysTickHandler` entry at
  trace line 57196; first deferred soft IRQ 60 delivered at line 61707 after
  the tick `rti` returned to user (`vPortMMUSWHandler` `0x1468`, `pvPortSwitch`
  `0x149e` at line 61717, 20 each across 1M steps).

Trace format: `<8hex addr>  <len>  <text>`; `.ram_code` executes at physical
`0x0000xxxx`, XIP at `0x01e0xxxx`. Trace a run with:
`./cache/pi32emu-src/target/release/pi32emu impl/g7pro-fw/build/g7pro-emu.elf --steps 1000000 --grow --trace > /tmp/tr_1m.txt 2>/dev/null`.

## Next steps

1. Add an optional debug UART/log ring after confirming SDK UART/overlay pins;
   keep host tests green.
2. Confirm board map (PA5 PLED, key-scan polarities) on the live unit
   non-invasively when hardware work is requested.
3. Port drivers incrementally: triggers (ADC), sticks (UART2 hjc723),
   IMU (I²C), rumble (MCPWM), SPI1 RGB, flash store, USB composite HID,
   Bluetooth Classic HID composite.
