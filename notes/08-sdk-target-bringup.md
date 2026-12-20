# SDK-backed target bring-up (GameSir G7 Pro / BR23)

Status: `impl/g7pro-fw` cross-builds with the native macOS pi32v2 clang 23.1.7
toolchain and links clean-room startup/glue code against the prebuilt
`fw-AC63_BT_SDK` LLVM bitcode archive (`cpu/br23/liba/{system,cpu}.a`).
With a locally patched `pi32emu` (see below) the image boots through `_start` →
CRT → `main`/`os_init`/`g7_setup_arch` → `task_create(app_core)` → `os_start`
into the full interrupt-driven FreeRTOS scheduler: tick IRQ 3, deferred
`swi 0` soft IRQ 60, `vPortMMUSWHandler`/`pvPortSwitch` context switches,
`sys_timer_task`, `g7_app_core_task` and IDLE0 all execute cleanly over 2M
emulated steps with no traps.

## Build

```sh
scripts/g7.sh build          # = make -C impl/g7pro-fw fw
scripts/g7.sh test           # host ASan/UBSan suite
cd impl/g7pro-fw && make emu-fw   # build/g7pro-emu.elf for pi32emu
```

`fw` links:

- clean-room objects: `src/target/{startup.S,crt_init.c,sdk_glue.c,sdk_wraps.c,app_main.c}`
  and the host-tested core modules `src/core/g7_*.c`
- `cpu/br23/liba/system.a`, `cpu/br23/liba/cpu.a`, and
  `toolchains/jl-toolchain/pi32v2/lib/clang/23/lib/pi32v2/libclang_rt.builtins.a`
- linker script `ld/br23-g7pro.ld` (section layout from SDK `cpu/br23/sdk.ld`,
  Apache-2.0), `--gc-sections --strip-debug --wrap=request_irq --wrap=xTaskCreate`.

Current ELF layout:

| section | size | VMA | LMA / notes |
|---|---:|---|---|
| `.text` | `0x5104` | `0x01e000c0` | XIP app slot, stock entry |
| `.ram_code` | `0x36fc` | `0x02000000` alias | loaded from `0x01e051c4`; copied to physical SRAM `0x0` |
| `.data` | `0x2e4` | `0x36fc` | loaded from `0x01e088c0` |
| `.irq_stack` | `0x848` | `0x39e0` | `stack_magic`, 0x800 supervisor stack `0x39f0..0x41f0` (`_cpu0_sstack_end`), `stack_magic0`, `boot_info` |
| `.bss` | `0x4780` | `0x4240..0x89c0` | zeroed by CRT; `irq_lock_cnt` at `0x4280` |
| `.mmu_tlb` | `0x1200` | `0x2c000` | `ram1`, NOLOAD |
| heap | `0x89c0..0x2bdc0` | ~143 KiB | ends before IRQ/MaskROM area |

`pi32v2-size` reports text 34816, data 740, bss 25032; `build/g7pro.bin` is
35556 bytes, sha256
`118cffa8e45fabb0cac25e3c143faa060784bfc7571a4aec1da202804d9d0a5d`.

(`build/g7pro-emu.elf` adds `libc_shim.c` and is a few sections larger; its
stack is `0x3a30..0x4230` and its `sys_timer_sem` is at `0x42f4`.)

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

The prebuilt archives are LLVM bitcode; `system.a`/`cpu.a` expect symbols that
the SDK board/app framework normally supplies. Minimal clean-room definitions:

- `btif_table[]`: `{102,6}`, `{110,6}`, `{0,0}` (MAC / freq offset).
- `task_info_table[]`: `app_core` (1, 1024/128), `sys_event` (7, 256/0),
  `btctrler` (4, 512/256), `btencry` (1, 512/128), `btstack` (3, 768/256),
  `systimer` (7, 128/0), terminator. `task_create` looks up stack/prio here.
- `low_power_param` ABI struct in `app_main.c` (SDK HID demo defaults;
  provisional until measured on the unit).
- LTO config constants (`vm_max_size_config=16 KiB`, `config_asser=0`, etc.),
  log-tag consts in `.LOG_TAG_CONST` (including `c_` tags), and hooks
  `cpu_assert_debug`, `is_pwm_led_on`, `chg_reg_get`, `eSystemConfirmStopStatus`.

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
- `local_irq_disable` (`0x02001430`): `cli; [0x10f1a8]=6; lockcnt[0x4280]++; csync; sti`.
  `local_irq_enable` (`0x0200144c`): decrement lockcnt; if zero `[0x10f1a8]=0`
  (no `sti`).
- `vPortSetupTimerInterrupt` (`0x01e01e28`): `request_irq(3, 1, handler=0x01e01ea0, 0)`;
  `TTMR_CNT=0`, `TTMR_PRD=clk/100-1` (959999 at 96 MHz), `TTMR_CON=0x41`.
- `xPortSysTickHandler` (`0x01e01ea0`): save `{psr, reti}` and
  `{rets, r3-r0}`; increment tick counters; ack `TTMR_CON |= 0x40`;
  `xTaskIncrementTick`; if switch needed `local_irq_disable; csync;
  xTaskSwitchContext`; compare `highCurrentTCB [0x3978]` vs
  `CurrentTCB [0x397c]`, if differ `swi 0`; `local_irq_enable`; restore; `rti`.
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

## Patched local `pi32emu` (IRQ/tick + special-register stack lists)

Upstream baseline: `f672701` ("Restructure the README, and pin the sweep counts
it had wrong"). Local patch saved at `probes/pi32emu-br23-irq.patch` (modified
files: `crates/pi32v2-emu/src/{lib.rs,regs.rs,semext.rs,elf.rs}` and
`crates/pi32v2-emu-cli/src/main.rs`; 5 files, +826/-3 lines).

Apply/build:

```sh
git clone <pi32emu> cache/pi32emu-src    # or use existing checkout
git -C cache/pi32emu-src checkout f672701
git -C cache/pi32emu-src apply /Users/christian/re/probes/pi32emu-br23-irq.patch
cd cache/pi32emu-src
RUSTC=/opt/homebrew/Cellar/rust/1.100.1/bin/rustc \
  /opt/homebrew/Cellar/rust/1.100.1/bin/cargo build --release -p pi32v2-emu-cli
RUSTC=/opt/homebrew/Cellar/rust/1.100.1/bin/rustc \
  /opt/homebrew/Cellar/rust/1.100.1/bin/cargo test -p pi32v2-emu --lib   # 93 passed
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
- Earlier local-only fixes also carried in the same patch: derived immediate
  precedence, derived stack ops, indexed-word shift-add, memory
  `bitset`/`bitclr`, SPI0 fake flash shim, Timer0 pending shim, `0x101000`
  clock-ready shim, PC masking for `0xfe00_0000`/`0x0200_0000`, `--grow`.

The stock binaries in `toolchains/pi32v2/` lack these fixes; use
`cache/pi32emu-src/target/release/pi32emu` for firmware verification.

### Emulator smoke test (current)

`src/target/libc_shim.c` (providing memory/string helpers plus no-op
`sfc_resume`) is linked only into `build/g7pro-emu.elf`; flashable `g7pro.elf`
keeps the MaskROM stubs via `PROVIDE()` in the linker script.

```sh
./cache/pi32emu-src/target/release/pi32emu impl/g7pro-fw/build/g7pro-emu.elf \
    --steps 300000 --grow --regs \
    --mem 0x3970:0x20 --mem 0x42f4:0x30 --mem 0x20f000:0x1c0
```

Observed clean runs (no traps):

- **300k steps**: 249 IRQs, `icfg=0x01090700`, `ipmask=0`, `ilat=0`,
  `pending=0`, `tick=0x1 pending=false`, `xTickCount=0x1f0` (496), running in
  user mode on the idle task stack (`sp=0x201580`, `usp=0x201590`,
  `CurrentTCB == highCurrentTCB`).
- **1M steps**: 952 `xPortSysTickHandler` entries; 20 `vPortMMUSWHandler`
  (`0x1468`) + 20 `pvPortSwitch` entries (`0x149e`) = 20 context switches;
  `sys_timer_task` first entered at trace line 60934; first
  `g7_app_core_task` at line 62785; `g7_app_core_task` loop (`0x1e0476c`)
  executed 10 times at lines 62786, 162307, 262068, 361780, 461548, 561260,
  661028, 760733, 860501, 960213 (~100 ticks / ~99.8k steps apart), confirming
  `os_time_dly(100)` delayed wakeups through the tick/switch path.
- **2M steps**: 2005 IRQs, `xTickCount=0x7aa` (1962), stopped mid
  `local_irq_disable` (`pc=0x143c`, `ipmask=6`, `icfg=0x01090500`) with no
  trap.
- First tick sequence verified in trace: tick entered around step 57214 from
  user `main` stack (`usp=0x41d4`, `ssp=0x4230`), restored `{rets,r3-r0}` and
  `{psr,reti}`, `rti`; first deferred soft IRQ 60 delivered at line 61725
  after return to user, entering `vPortMMUSWHandler`.

Trace format: `<8hex addr>  <len>  <text>`; `.ram_code` executes at physical
`0x0000xxxx`, XIP at `0x01e0xxxx`. Trace a run with:
`./cache/pi32emu-src/target/release/pi32emu impl/g7pro-fw/build/g7pro-emu.elf --steps 1000000 --grow --trace > /tmp/tr_1m.txt 2>/dev/null`.

## Next steps

1. Add a minimal safe board bring-up: PA5 PLED heartbeat via SDK GPIO only
   after confirming pins/API against stock, then an optional debug UART/log
   ring; keep host tests green.
2. Confirm board map on the live unit non-invasively when hardware work is
   requested.
3. Port drivers incrementally: buttons, triggers (ADC), sticks (UART2 hjc723),
   IMU (I²C), rumble (MCPWM), SPI1 RGB, flash store, USB composite HID,
   Bluetooth Classic HID composite.
