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
`sys_timer_task`, `g7_app_core_task` and IDLE0 all execute cleanly with no
traps. Board bring-up now includes the stock-matched PA5 PLED path, the
5-phase key-matrix scan, and the complete Stage-1 hardware smoke image:
crash-loop/combo safety nets (`.g7_noinit` guard + early Home+Options UBOOT
entry), read-only 24C64 I²C EEPROM probe/sensor read/full dump, CDC ACM USB
debug log (VID `0x3537`, PID `0x01AB`) and a 4 KiB ring/command console.
`g7_app_core_task` scans keys once per OS tick, debounces them, logs key
changes and toggles the PLED heartbeat every 100 scans; the `g7_log` task
flushes queued lines once the host opens CDC. Stage-2 Classic BT composite HID
integration is now built and emulator-tested at 7.5M steps (`ticks=3097,
irqs=9242, scans=374`, guard cleared, EEPROM ABSENT, log ring intact, 0 drops);
live hardware verification is the only remaining step.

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

- clean-room objects: `src/target/{startup.S,crt_init.c,sdk_glue.c,sdk_stubs.c,sdk_wraps.c,app_main.c,board.c,g7_eeprom.c,g7_log.c}`
  and the host-tested core modules `src/core/g7_*.c`
- real SDK units compiled from `fw-AC63_BT_SDK`: the 8
  `apps/hid/config/*.c` files (`build/sdkcfg/*.o`), `cpu/br23/adc_api.c` and
  `cpu/br23/iic_hw.c`. Config uses the defines/includes from
  `apps/hid/board/br23/Makefile` plus
  `toolchains/jl-toolchain-linux/pi32v2/include`; clang 23 needs
  `-Wno-implicit-int -Wno-incompatible-pointer-types` and
  `_ABS(x)=__builtin_abs(x)` for `adc_api.c`.
- Stage-1 USB CDC SDK units (`build/sdk_usb/*.o`, compiled with the
  per-unit preinclude `include/sdk_usb/g7_sdk_usb_preinclude.h`):
  `apps/common/device/usb/{usb_config.c,device/usb_device.c,device/user_setup.c}`,
  our Apache-2.0-adapted `src/sdk_usb/g7_cdc.c`, and `src/sdk_usb/g7_usb.c`
  (strong descriptor/string hooks + wrappers). The emulator links a separate
  `build/sdk_usb_emu/g7_usb.o` compiled with `-DG7_EMU_BUILD=1` so
  `g7_usb_start()` skips unmodeled USB SIE MMIO; the flashable target never
  defines that macro.
- `cpu/br23/liba/system.a`, `cpu.a`, `btctrler.a`, `btstack.a`, `update.a`,
  `crypto_toolbox_Osize.a`, and
  `toolchains/jl-toolchain/pi32v2/lib/clang/23/lib/pi32v2/libclang_rt.builtins.a`.
  **Order matters:** `btctrler.a` must precede `btstack.a` so its weak
  `ll_generate_dh_key`/`ll_read_local_p256_public_key` in `ll_keys.c.o`
  satisfy references before `btstack.a`'s strong `mesh_hci.c.o` is pulled in.
- linker script `ld/br23-g7pro.ld` (section layout from SDK `cpu/br23/sdk.ld`,
  Apache-2.0), `--gc-sections --strip-debug --wrap=request_irq --wrap=xTaskCreate`.

Current ELF layout (`pi32v2-size`: text 55,684 / data 836 / bss 44,592;
`build/g7pro.bin` 56,520 bytes, sha256
`77b86f6f546e256ecca3af4d40a1d7d5a48b06dff60fdb8444fbbb50dc5a4996`;
`emu-fw` text 49,456 / data 840 / bss 34,960):

| section | size | VMA | LMA / notes |
|---|---:|---|---|
| `.text` | `0x9aa4` | `0x01e000c0` | XIP app slot, stock entry |
| `.ram_code` | `0x3810` | `0x02000000` alias | copied to physical SRAM `0x0`; includes `g7_enter_isp` at `0x020013e6` |
| `.data` | `0x344` | `0x3810` | initialized data |
| `.irq_stack` | `0x848` | `0x4440` | `stack_magic`, 0x800 supervisor/IRQ stack with boot/USP pointer at `_cpu0_sstack_end-0x400`, `stack_magic0`, `boot_info` |
| `.bss` | `0x9fe8` | `0x43a8..0xe390` | zeroed by CRT; includes `g7_eeprom_dump_buf` `0x4aa8` (8 KiB), `g7_log_ring` `0x6ac0` (4 KiB), `stack_mem` `0xcf50` |
| `.g7_noinit` | `0x28` | `0xd780..0xd7a8` | NOLOAD `.g7_noinit` outside `_bss_start.._bss_end`; `g7_nv` guard state, followed immediately by `HEAP_BEGIN=0xd7a8` |
| `.mmu_tlb` | `0x1200` | `0x2c000` | `ram1`, NOLOAD |
| heap | `0xd7a8..0x2bdc0` | ~120 KiB | ends before IRQ/MaskROM area (`HEAP_END=0x2bdc0`) |

Earlier commits were smaller (`c423f3e` text 36,468 / bin 37,188 B; `848ee93`
text 46,752 / bin 47,592 B); growth is the compiled SDK config + `adc_api`,
Stage-1 safety nets, EEPROM driver, USB CDC units and log ring/task.

(`build/g7pro-emu.elf` adds `libc_shim.c` and the `G7_EMU_BUILD` USB object:
text 49,456, data 840, bss 34,960. Current key-scan exports:
`g7_key1_raw=0x4a78`, `g7_key2_raw=0x4a7c`, `g7_key1_changed=0x4a80`,
`g7_key1_logical=0x4a84`, `g7_key_scan_count=0x4a88`,
`g7_pled_state=0x4a8c`; `g7_log_ring=0x4aac`, `g7_log_head=0x5d98`,
`g7_log_tail=0x5d9c`, `g7_log_dropped=0x5aac`, `g7_eeprom_status=0x5ab8`,
`g7_usb_started=0x5cc0`, `g7_usb_rc=0x5cc4`, `g7_boot_count=0x5ce4`,
`xTickCount=0x3ae4`, `g7_app_core_task=0x01e0713a`; resolve symbols from the
ELF in tooling instead of hard-coding.)

### SDK allocator / stack-MMU runtime (decoded while debugging scheduling)

Disassembled `system.a` members `vmalloc.c.o`, `pmalloc.c.o`,
`heap_mmu.c.o`, `sbrk.c.o`, `tasks.c.o`, `port.c.o` to explain the scheduler
bring-up:

- SDK memory is divided into `stack_mem` (`0xaf5c` globals in the stock
  layout: `v_mems.0/1/2` pointers, `physics_mem`), `HEAP_BEGIN..HEAP_END`
  (`0xb228..0x2bdc0` in stock) and `HEAP1_BEGIN..HEAP1_END`
  (`0x2d200..0x2ff80`); `memory_init()` fills a 480-bit free bitmap at
  `stack_mem` using `bitset`/`bitclr` and sets up virtual-memory blocks.
- `vmalloc_`/`vmalloc_v2`/`vfree_v2`/`vcopy_` allocate/move memory through
  the BR23 MMU TLB (`mmu_tlb` at `0x2c000`, `0x1200` bytes mapped into the
  RAM1 window used by FreeRTOS task switching). `xTaskCreate` allocates a TCB
  plus task stack through this allocator; `pvPortSwitch` relocates the
  outgoing task's live stack (up to 1280 bytes) with a `vfree_v2` +
  `vmalloc_v2` + `vcopy_` sequence (~700 emulated instructions).
- The earlier allocator assertions/loops were **not** an allocator bug:
  pi32emu misdecoded the vendor post-increment halfword store
  `d0 ed b3 80` (`h[r11++=2] = r8`) as `lh.z r8, [r11++=3]`, so `vmalloc_`
  never wrote its bitmap entry and corrupted its bookkeeping. Fixed by
  pi32emu finding-16 handler below; after that fix and the `TICK_DIV` change
  the scheduler and `g7_log` task both make steady progress.

## Startup / CRT / IRQ contract

Stock v2.55 startup (`0x1e000c0`) was used as the boot contract:

1. `_start` (`src/target/startup.S`): `cli`, preserve UBOOT `boot_info` in `r0`,
   set `ssp = _cpu0_sstack_end` and `sp = _cpu0_boot_stack_end`, clear
   `icfg[9:8]` (`& 0xfffffcff`), call `g7_crt_entry`.
   - Real BR23 ROM/UBOOT enters the app in user mode (`rom.lst`: `_user_mode`
     at `0x110ff4` via `rti`; `Run_App` at `0x111c1e` clears `icfg` bit 8 and
     executes `cli` before calling the app). The operating contract is
     therefore user stack in `sp` (USP) and supervisor/IRQ stack in `ssp`.
     Stock v2.55 `_start` points both at `0xe210` and leaves interrupts off
     until FreeRTOS first task launch, where `pvPortSwitch` sets
     `usp = task stack`, `sp = ssp`, `sti`, `rti`.
   - Our `g7_setup_arch()` enables IRQs before that first switch, so the two
     roles must be separate from `_start` onward: the linker defines
     `_cpu0_boot_stack_end = _cpu0_sstack_end - 0x400`; the boot/user stack
     uses the lower 0x400 bytes pre-scheduler while IRQ entry switches to
     `ssp` at the top 0x400 bytes. The boot stack is dead after first task
     launch, so supervisor can use the full 0x800-byte region. Without this
     split a tick IRQ saved USP and switched `sp=ssp` onto the same stack,
     overwriting active boot frames.
2. `g7_crt_entry` (`src/target/crt_init.c`) copies `.ram_code` to physical
   SRAM `0x0`, copies `.data`, zeroes `.bss`/`.bss1`, stores the UBOOT arg in
   `g7_uboot_arg`, calls SDK `boot_info_init(boot_arg)` if non-zero, then
   `main()`.
3. `main` (`src/target/app_main.c`) calls `wdt_close`, `os_init`,
   `g7_setup_arch`, `task_create(g7_app_core_task, NULL, "app_core")`,
   `os_start()`, and falls into an `idle` loop.

`g7_setup_arch` order matches stock:

1. `memory_init`; `log_early_init(1024)` (stock startup initialises the SDK
   log mutex/pool before any `log_print`; without it the first log line from
   SDK initcalls blocks forever in `os_mutex_pend(&log_mutex, 0)`); fill
   `stack_magic`/`stack_magic0`; `wdt_close`; `port_init`.
2. Clock: `clk_init_osc_ldos(3)`, `clk_init_osc_cap(0x0a,0x0a)`,
   `clk_voltage_init(ADAPTIVE, SYSDVDD_126V, LDO15, VDC13_140V)`,
   `clk_early_init(PLL_BT_OSC, 24 MHz, 24 MHz)`.
   - Boot at 24 MHz from power-up (matching SDK `cpu/br23/setup.c`,
     `TCFG_CLOCK_SYS_HZ=24000000`, and standard HID boards) so the FreeRTOS
     tick timer (`TTMR_PRD = clk_get("sys")/100 - 1`) and `g7_bt_start()`'s
     BT clock agree without a runtime 96→24 MHz switch. BR23 USB/BT 48 MHz
     comes from the independent PLL48M whenever active. `g7_bt_start()` only
     calls `clk_set("sys", BT_NORMAL_HZ)` if `clk_get("sys")` differs;
     `clk_set`'s unseeded `last_clk` cache would otherwise perform a real
     clock switch even at the same frequency, slowing the 10 ms tick 4x and
     potentially dropping USB.
3. `tick_timer_init`; `request_irq(0, prio 2, exception_irq_handler, 0)` and
   `request_irq(1, prio 2, exception_irq_handler, 0)`; `sys_timer_init`;
   `__crc16_mutex_init`.
4. `power_init(&g7_power_param)` (BR23 SDK HID-demo defaults; provisional until
   measured on the unit). This ordering matters because `sys_timer_init`
   initializes `usr_timer_head` before `power_init` adds timers.
5. `g7_irq_global_enable()`: `cli`, `q32DSP(0)->IPMASK [0x10f1a8] = 0`, read
   `icfg`, OR `0x300` (open the bit-9 `sti` gate and bit-8 second gate), write
   `icfg`, `csync`, `sti`. Stock `_start` clears `icfg[9:8]`; stock's first
   task launch (`sti` in `xPortStartScheduler`) starts taking interrupts only
   after FreeRTOS has installed task stacks. Opening both gates explicitly is
   the measured-correct requirement from hwtest app2/app3; the exact stock
   path that restores bit 8 remains open, but our early enable is now safe
   because boot/USP and supervisor/IRQ stacks are disjoint from `_start`.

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
`crates/pi32v2-emu-cli/src/main.rs`; 6 files, +1696/-4 lines).

Apply/build:

```sh
git clone <pi32emu> cache/pi32emu-src    # or use existing checkout
git -C cache/pi32emu-src checkout f672701
git -C cache/pi32emu-src apply /Users/christian/re/probes/pi32emu-br23-irq.patch
cd cache/pi32emu-src
RUSTC=/opt/homebrew/Cellar/rust/1.100.1/bin/rustc \
  /opt/homebrew/Cellar/rust/1.100.1/bin/cargo build --release -p pi32v2-emu-cli
RUSTC=/opt/homebrew/Cellar/rust/1.100.1/bin/rustc \
  /opt/homebrew/Cellar/rust/1.100.1/bin/cargo test -p pi32v2-emu --lib   # 101 passed
```

What the patch adds:

- IRQ/tick state (`icfg` derived bits, `ipmask`, `ilat`, `pending`,
  `irq_levels`, `tick_ctl`/`tick_pending`, `irqs_taken`) and `take_irq()`;
  MMIO read/write for TTMR, ICFG bank, IPND, ILAT, IPMASK; SWI/CLI/STI/RTI;
  user/supervisor stack switch and gate8 save/restore on entry/`rti`
  (`lib.rs`).
- **Scheduler tick period (`TICK_DIV=100`, was 1000).** The SDK programs
  `TTMR_PRD = clk/100 - 1` (960,000 cycles / 10 ms); the emulator counts one
  cycle per instruction, so it divides the period by `TICK_DIV`. At 1000 a
  tick was only ~959 instructions, smaller than `pvPortSwitch`'s ~700-
  instruction stack relocation. `os_time_dly(1)` therefore expired *during*
  every context switch and the tick ISR woke the higher-priority `g7_log`
  task (priority 5) before lower-priority `app_core` (priority 1) executed a
  single instruction (`g7_log_head` grew to 0x208 while `g7_key_scan_count`
  stayed 0). At `TICK_DIV=100` a tick is ~9,600 instructions at the old
  96 MHz clock; at the current 24 MHz boot clock it is ~2,400 instructions —
  ticks fire 4x as often per emulated instruction — and both tasks still make
  steady progress. The crash-loop guard needs ~6M steps for 300 scans, so the
  smoke budget is 7.5M steps. This is an emulator time-scale fix only;
  firmware priorities are unchanged and the real 10 ms tick is untouched.
- Special-register offsets `RETE=0x104`, `RETX=0x108`, `SR4=0x110` alongside
  `RETI`, `RETS`, `PSR`, `ICFG`, `USP`, `SSP` (`regs.rs`).
- `special_stack_list()` for the short special-register stack-list encodings,
  with push/`psr` flag-clear semantics (`semext.rs`); tried after `stack_list`
  for group 0.
- **Finding-16 derived fix: `postinc_halfword()`** in `semext.rs`, dispatched
  before `if_block()`. It implements the eight 4-byte post-increment halfword
  rows `hw0 & 0x1ff8 == 0x0dd0` (group 7 `0xedd0..=0xedd7`; `0xfdd0` is a
  conditional branch and is excluded): signed 2-bit high displacement at
  weight 256 in `hw0[1:0]` (bit0 `+256`, bit1 `-512`), half selector `hw0`
  bit2 (loads sign-extend, stores write `rA.h`), store bit `hw1` bit0, low
  displacement `(hw1 & 0x0e) + (((hw1 >> 8) & 0xf) << 4)`; the access uses
  the *old* `rB` address and then `rB += imm`. Semantics were checked against
  `llvm-mc`. Added two `DEFECTS` entries for spec lines
  `pi32v2_ins_loadstore.sinc:275` (`d0 ed 01 00`: spec `lh.z r0, [r0++=0x1]`,
  vendor `h[r0++=0] = r0`) and `:320` (`d4 ed 01 00`: spec
  `lh.s r0, [r0++=0x1]`, vendor `h[r0++=0] = r0.h`), plus regression test
  `semext::tests::the_postincrement_halfword_family_accesses_then_advances`
  (includes the firmware witness `d0 ed b3 80` → `h[r11++=2] = r8`). The
  firmware hit this row inside `vmalloc_` (see allocator section above); the
  old decode turned the bitmap store into a load and caused the allocator
  assertion/scheduling failure that blocked `g7_app_core_task`.
- ELF LMA loading (`elf.rs`) and `--regs` diagnostics extended with
  `usp/ssp/icfg/ipmask/ilat/pending/irqs/tick` (CLI `--regs`).
- **Word immediate-store family fix (`39564e0`):** the spec p-code for
  `pi32v2_ins_loadstore.sinc:537` (`0xea40..0xea5f`) wrote a raw field as the
  store value instead of the immediate; witness `40 ea 50 c1` spec
  `sw 0x150, [r12+0x0]` vs vendor `[r12+0] = 0x500050`. The fix decodes the
  whole derived `0xea40..0xea7f` word immediate-store grid (siblings
  `:547/:557/:567` already unpacked shifted values; signed offsets select via
  `hw0[4:5]`) and fixes the raw `imm1625` write. This unblocked
  `switch_to_hrc` and the Stage-2 BT init path.
- Local BR23 P33 SPI-bridge and GPIO input model (`lib.rs`): 3-byte P33
  frames on `SPI_DAT`/`SPI_CON` (`0x1e3e0c`/`0x1e3e08`; read `0x80`, write
  `0x00`, OR `0x20`, AND `0x40`, XOR `0x60`; CON bit4 self-clearing trigger,
  bit1 ready=0; frame resets on bit0 edges), 256-byte register file keyed by
  low address byte, computed `R3_PR_IN` (`0x98`) from PR0/PR1 keys, driven
  rows and P33 pulls, and computed `PORTA..D.IN` (`0x1e5004/44/84/c4`) from
  output latches, direct key-pin injection and matrix rows/columns.
- CLI `--key1 <hex>` / `--key2 <hex>` inject raw stock key1/key2 scan words
  (bit=1 pressed) into the pin model; `--regs` prints P33 `pr_in/pr_dir/.../clk`.
- 5 new lib unit tests for the GPIO/P33 model plus the finding-16 regression
  (101 total with the IRQ/tick, special-stack and load/store fixes).
- Earlier local-only fixes also carried in the same patch: derived immediate
  precedence, derived stack ops, indexed-word shift-add, memory
  `bitset`/`bitclr`, SPI0 fake flash shim, Timer0 pending shim, `0x101000`
  clock-ready shim, PC masking for `0xfe00_0000`/`0x0200_0000`, `--grow`.
- Temporary debug example `crates/pi32v2-emu-cli/examples/dbg.rs` used while
  tracing the scheduler was removed before committing the patch.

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

## Stage-1 hardware smoke image (safety nets + EEPROM + USB CDC log)

All Stage-1 pieces are compiled into both `g7pro.elf` and `g7pro-emu.elf`;
nothing here has touched flash yet. Before the first live write the packer
requires stock backup sha256 `e158b1b4…bc16` and only rewrites slot B.

### Safety nets (`src/target/app_main.c`, `include/g7_boot.h`)

- **Crash-loop guard:** `struct g7_noinit g7_nv` lives in `.g7_noinit`
  (`0xd780..0xd7a8`), a NOLOAD range outside `_bss_start.._bss_end` so the CRT
  zero loop never clears it across a reset; `HEAP_BEGIN` starts immediately
  after it. Magic `0x67375001`; on random power-on RAM the struct is reset
  (`boots=0`, `run=0`) and then `boots++`/`run++`. Reaching
  `G7_STABLE_SCANS=300` scans (~3 s at the 10 ms tick) calls
  `g7_guard_mark_stable()` (`run=0`, `g7_guard_cleared=1`, crumb 8). Three
  boots that fail to reach stability (`run >= 3`) clear `run`, record crumb
  `0xEE` and call `g7_request_isp(G7_ISP_REASON_CRASH_LOOP=2)`. `rst_src` is
  read from P33 `P3_RST_SRC` (`0x12`) on every boot; a 16-byte breadcrumb
  ring (`g7_nv.last[]`) plus 8-byte `early[]` tracks init stages.
- **Early UBOOT combo:** right after `port_init()` and before clocks/RTOS,
  `g7_board_isp_combo()` reproduces the stock board pin init (`PA1` output low,
  `PA14` output high, `PA6`/`PD5` low, all key pins/pull-ups) and the stock
  scan prologue/phase-3 setup (`PA13` output high while `PB8/PA4/PA7` are
  analog and `PA5` is driven low), then checks Home (`PB11` low) and
  Options/Menu (`PC7` low). If either is high it returns 0. Earlier firmware
  only configured PB11/PC7/PA5 and left `PA1`/`PA14`/`PA13` at reset state,
  which can make the combo miss on hardware (the emulator model did not
  model that dependency). On success it clears `run`, records crumb `0xB0`
  and calls `g7_request_isp(G7_ISP_REASON_COMBO=1)`.
- **Runtime UBOOT safety net:** the app main loop also counts consecutive
  scans with `(key1 & 0x140000) == 0x140000` (Home + Options) and after 30
  scans (~300 ms) clears `run`, records crumb `0xB0` and calls
  `g7_request_isp(G7_ISP_REASON_COMBO=1)`. This lets the user enter UBOOT
  from a running firmware without needing a clean power-on, even if the
  controller is kept alive by its battery while USB is replugged.
- **ISP entry:** `g7_enter_isp()` is in `.volatile_ram_code`
  (`0x020013e6`, physical SRAM) because `hw_mmu_disable()` turns the flash
  mapping off and later code must still execute: `local_irq_disable`,
  `ram_protect_close`, `hw_mmu_disable`, `nvram_set_boot_state(2)` (MaskROM
  USB UBOOT state), `PWR_CON [0x1e0000] |= 1<<4` soft reset, then spin.
  Reasons exported in `g7_isp_reason`: 0 none, 1 combo, 2 crash loop, 3 CDC
  `boot` command.
- **CDC `boot` command:** queued console command in `g7_log.c` logs
  `cmd: entering UBOOT` then calls `g7_request_isp(G7_ISP_REASON_BOOT_CMD)`.

### Read-only 24C64 EEPROM (`src/target/g7_eeprom.c`, `include/g7_eeprom.h`)

- Hardware I²C config matches stock `0x1e07ffa`: SDK `hw_iic_cfg[]` with
  `port='C'` (PB4 SCL / PB6 SDA), baudrate `G7_I2C_HZ=480000`, `hdrive=1`,
  `io_filter=0`, `io_pu=0`, `role=IIC_MASTER`. The real SDK unit
  `cpu/br23/iic_hw.c` is compiled and supplies `hw_iic_init/start/stop`.
- Register helpers use `JL_IIC` at `0x1e2400` (`con0`, `buf`, `baud`,
  `con1`) with bounded waits: `G7_IIC_SPIN=20000` on `CON0` bit15
  `PND`, clearance via bit14, NACK/Ack checks; every timeout increments
  `g7_iic_timeouts`. There is **no write transaction** in this module.
- Boot path `g7_eeprom_boot_read()`: `hw_iic_init(0)` (`init_rc`), pure probe
  START + 8-bit write address `0xA0` + STOP (no data byte, so a 24C64 does not
  program anything), then if present random-read 3 bytes at EEPROM `0x1840`
  (stock sensor record) with repeated START. `status` values: 0 uninit,
  1 OK, 2 init err, 3 ABSENT, 4 read err; exports
  `g7_eeprom_status/init_rc/present/sensor_ok/sensor_word/sensor_sentinel`
  (sentinel requires `sensor[1]==0x6a && sensor[2]==0xa6`) and
  `g7_eeprom_sensor[3]`. On-demand `g7_eeprom_dump_all()` reads all 8 KiB in
  32-byte chunks into `g7_eeprom_dump_buf` and updates
  `g7_eeprom_dump_ok/len`; the CDC console `eeprom` command calls it.
- Emulator behavior (no I²C peripheral model): `hw_iic_init` returns 0,
  the first pending wait times out (`timeouts=1`), probe fails, `status=3`
  ABSENT, `present=0`, sensor not read, dump not run. This is the expected
  negative-path test; physical bus/chip presence needs the live unit.

### USB CDC debug log (`src/sdk_usb/`, `include/sdk_usb/`, `src/target/g7_log.c`)

- Per-unit preinclude `include/sdk_usb/g7_sdk_usb_preinclude.h` includes
  `board_config.h` first (locking the HID demo's other settings), then
  overrides `TCFG_PC_ENABLE=1`, `USB_DEVICE_CLASS_CONFIG=0x10` (CDC),
  `TCFG_APP_PC_EN=TCFG_PC_ENABLE`, `TCFG_OTG_USB_DEV_EN=0`, and includes
  `usb_common_def.h` / `usb_std_class_def.h`. `sdk_stubs.c` defines
  `efuse_get_host_type_check_en()` returning 0 for SDK `user_setup.c`.
- Compiled SDK USB units with that preinclude: `usb_config.c`,
  `device/usb_device.c`, `device/user_setup.c`. `src/sdk_usb/g7_cdc.c` is an
  Apache-2.0 adaptation of SDK `cdc.c` with two fixes: initialize bulk
  endpoints once per bus reset on `SET_CONTROL_LINE_STATE` (Linux raises DTR
  on every open and the SDK's unconditional re-init dropped the in-flight
  packet) and clear port-open state on reset; it adds `g7_cdc_port_open()`.
- Strong descriptor/string hooks in `src/sdk_usb/g7_usb.c` override weak
  SDK defaults: VID `0x3537`, PID `0x01AB` (log-only identity), bcdUSB
  `0x0200`, class/subclass/protocol 0/0/0 at device level (CDC at interface),
  `bMaxPacketSize0=64`, strings `GameSir` / `G7 Pro debug log` /
  `G7PRO000001`, language `0x0409`, `0xEE` OS descriptor `MSFT100` vendor
  code 1. Endpoints follow SDK CDC layout: EP `0x82` interrupt IN,
  bulk OUT `0x02`, bulk IN `0x83`.
- `app_core` calls `usb_device_mode(0, CDC_CLASS)` via `g7_usb_start()` after
  RTOS start and records `g7_usb_started=1` / `g7_usb_rc`. Wrappers
  `g7_usb_port_open/tx_ready/read/write` keep SDK headers out of target C.
  The log task checks `g7_usb_port_open()` (which sets `g7_usb_open_seen`)
  before **any** USB register access, so the emulator never touches
  unmodeled USB SIE MMIO. The emulator-only `g7_usb.o` (`-DG7_EMU_BUILD=1`)
  makes `g7_usb_start()` return `rc=0, started=1` without calling the SDK;
  flashable `g7pro.elf` does not define it.
- `g7_log.c`: 4 KiB ring (`g7_log_ring`) of timestamped lines
  (`jiffies_msec()` -> `"%5u.%03u "`), `G7_LOG_LINE=96` bytes (kept under
  pi32emu's 128-byte derived stack-offset limit; note `g7_log` computes
  `sp+128` only as an address, accesses stay below 128), CRLF terminated,
  truncated lines, interrupt-protected enqueue that drops whole oldest lines
  when full (`g7_log_dropped`). Priority-5 task `g7_log` (384 words, created
  by `os_task_create(... "g7_log")`, `sys_timer_add` fallback) wakes every
  tick, and when CDC is open drains up to 2×64 B per call, polls commands,
  and reports dropped lines once the ring empties. Ring exports:
  `g7_log_head/tail/dropped/rx`, `g7_log_task_created/rc/ticks`,
  `g7_log_flush_calls`.
- Console commands: `help`, `boot` (ISP reason 3), `reset`
  (`p33_soft_reset`), `eeprom` (dump all 8 KiB into buffer), `dump <addr>
  <len>` (bounded 256 B, 16 B/line). Startup logs boot/guard/EEPROM/USB
  lines; key changes log two lines per event (raw/changed and
  accepted/logical) to stay under 96 B; guard stable clear logs once.
- Emulator result at 7.5M steps: `g7_log_task_created=1`, `task_rc=0`,
  `task_ticks=flush_calls=3067`, ring `head=546 tail=0 dropped=0`; ring
  bytes contain the expected startup, key and `guard: stable after 300
  scans` lines; `g7_usb_started=1`, `g7_usb_rc=0`, `g7_usb_open_seen=0`
  (no host DTR in emulator). Target-side USB enumeration, descriptors and
  live CDC console behavior are only verified once flashed and connected.

### Emulator smoke test (current)

`src/target/libc_shim.c` (providing memory/string helpers plus no-op
`sfc_resume`) is linked only into `build/g7pro-emu.elf`; flashable `g7pro.elf`
keeps the MaskROM stubs via `PROVIDE()` in the linker script.

Automated smoke (recommended):

```sh
scripts/g7.sh emu-test     # or: make -C impl/g7pro-fw emu-test
```

`tools/emu_smoke.py` resolves symbol addresses from the ELF with
`pi32v2-nm`, runs the patched `cache/pi32emu-src/target/release/pi32emu` for
**7,500,000 steps** by default with `--key1 0x717fcfff --key2 0x3`, and
asserts:

- exit 0 / no trap, `irqs > 0`, `xTickCount >= 300`, raw key words match
  injection, scan count > 0, debounced logical mask `0xc00fffff`, PLED
  heartbeat parity;
- guard/boot: `g7_boot_count == 1`, `g7_boot_rst_src == 0x0`,
  `g7_guard_magic == 0x67375001`, `g7_guard_cleared == 1` after 300 scans,
  `g7_isp_reason == 0`; the separate combo run (`--steps 100000
  --expect-isp-reason 1`) injects Home+Options and asserts ISP reason 1;
- EEPROM negative path: `status == 3` (ABSENT), `init_rc == 0`, `present ==
  0`, `sensor_ok/sensor_word/sensor_sentinel == 0`, `dump_ok/dump_len == 0`,
  `iic_timeouts >= 1`;
- USB/log: `g7_usb_started == 1`, `g7_usb_rc == 0`, `g7_usb_open_seen == 0`,
  `g7_log_head > 0`, `g7_log_tail == 0`, `g7_log_dropped == 0`, log task
  created with `rc == 0` and `task_ticks > 0`, `flush_calls > 0`, and the
  full 4 KiB ring contains the required lines:
  `g7pro Stage-1 bring-up`,
  `boot: rst_src=0x0 boots=1 run=1`,
  `guard: magic=0x67375001 cleared=0`,
  `eeprom: status=3 init_rc=0 present=0 timeouts=`,
  `eeprom: sensor=00 00 00 sentinel=0`,
  `usb: started=1 rc=0 open=0`,
  `keys: raw1=716bcfff raw2=3 changed=00000000`,
  `keys: accepted=716bcfff logical=c00fafff`,
  `guard: stable after 300 scans`.

Latest normal run at 7.5M steps: `ticks=3097, irqs=9242, scans=374`,
`key1_changed=0`, `boot_rst=0x0`, `log_head=546`, `log_task_ticks=3067`,
`flush_calls=3067`, `dropped=0`. Combo run passes with `reason=1`.

Manual run (addresses are resolved from the current ELF, see fields above):

```sh
T=toolchains/jl-toolchain/pi32v2/bin
./cache/pi32emu-src/target/release/pi32emu impl/g7pro-fw/build/g7pro-emu.elf \
    --steps 7500000 --grow --regs --key1 0x717FCFFF --key2 0x3 \
    --mem 0x3ae0:0x18 --mem 0x4a78:0x1c --mem 0x5ab0:0x18 \
    --mem 0x5cc0:0x18 --mem 0x5d98:0x40 --mem 0x1e5000:0x20 \
    --mem 0x1e5200:0x10 --mem 0x1e3e00:0x10
```

(Symbol VAs shift with recompiles; refresh them via
`$T/pi32v2-nm impl/g7pro-fw/build/g7pro-emu.elf | grep <name>`.)

Trace format: `<8hex addr>  <len>  <text>`; `.ram_code` executes at physical
`0x0000xxxx`, XIP at `0x01e0xxxx`. Earlier 1M/2M-step runs before the
`TICK_DIV=100` fix and `g7_log` task validated the tick IRQ 3 / `swi 0` soft
IRQ 60 delivery path, 20 context switches over 1M steps, and `app_core`
wakeups roughly 100 ticks apart; those traces are superseded by the current
7.5M-step smoke output above.

## Live Stage-1 verification (first flash, 2026-12-19)

Flash: `scripts/g7.sh vm-write impl/g7pro-fw/build/g7pro-slot.bin 0x86000`
(chip key `0x4317`, flash ID `0xcd7114`; backup sha256 verified by packer).
Device re-enumerated as CDC `3537:01ab` "G7 Pro debug log"
(`/dev/cu.usbmodemG7PRO0000011`). Capture via `probes/g7_cdc.py`.

Boot log (`live-after-pa1.txt`):

```
boot: rst_src=0x40 boots=3 run=1
guard: magic=0x67375001 cleared=0
eeprom: status=1 init_rc=0 present=1 timeouts=0
eeprom: sensor=02 6a a6 sentinel=1
usb: started=1 rc=0 open=0
keys: raw1=00000000 raw2=0 changed=00000000
keys: accepted=00000000 logical=00000000
guard: stable after 300 scans      (at 3.090 s)
```

- **PA1 root cause (confirmed live):** stock board init calls
  `0x1e07900(1)` at `0x1e0c0b0`; that helper *clears* `PORTA.OUT` bit 1, so
  PA1 is **output LOW** after init and is only driven high in
  sleep/pre-reset/wake paths. Earlier bring-up drove PA1 high, which broke
  both the EEPROM bus (PB4 SCL/PB6 SDA pulled low, `PORTB.IN` `0xa76` →
  `0xa26`) and face-button reads (bits 14..17 idle high). `board.c` now uses
  `pin_output_low(g7_porta, G7_BIT(1))`.
- **Live PA1 toggle (no reflash, `live-pa1-toggle.txt`):** `pa1 1` →
  `out=00004002`, `keys raw1=0003c000 changed=0003c000`,
  `accepted=0003c000 logical=00000f00`, `ioB in=00000a26`; `pa1 0` →
  `out=00004020`, `raw1=0 changed=0003c000 accepted=0 logical=0`,
  `ioB in=00000a76`. RAM dump after `pa1 1`: `4a8c: 00 c0 03 00 ... 0f 00 00`
  (`g7_key1_raw=0x3c000`, `g7_key1_logical=0xf00`); after `pa1 0` it clears.
- **Face-button polarity (partly live-confirmed):** with PA1 low and the
  scanner's PA13-high pre-phase, `PA15/PR0/PB2/PB1` idle LOW and A (PA15)
  press sets key1 bit14 (`0x4000`) live; driving PA1 high forces all four
  face bits high (`raw1=0x3c000`/`logical=0xf00`), so the earlier wording
  "all face buttons active-high confirmed" was premature. Live physical
  capture has only confirmed bit14=A; bits 15/16/17 = B/X/Y remain
  stock-decoded labels pending a live capture of those three buttons.
  `logical` maps IDs 9..12 to `0xf00`.
- **EEPROM live:** `status=1 init_rc=0 present=1 timeouts=0`,
  sensor record `02 6a a6`, `sentinel=1`; `reprobe` repeats identically;
  `eedump 0x1840 16` returns `02 6a a6 ff ...` (rest erased). No writes.
- **`iicdiag` live:** `clk_lsb=32000000 con0=000020c9 buf=000000ff
  baud=00000000 con1=00008000`; `iomap0=0000000f iomap1=00080000`;
  `pb out=00000000 in=00000a76 dir=0000ffff die=0000fa76 pu=00000826
  pd=00000000` (two lines after shortening); forced PU readback stays
  `00000a76`. Raw address probe: IE=0 `before=000020c9 n=165 after=0000a041
  clr=00002041`; IE=1 `before=000021c1 n=176 after=0000a141 clr=00002141`;
  stop `con0=2041/2141 con1=00008000`. Note `BAUD` register reads 0 yet the
  EEPROM answers, so `hw_iic_init` timing is working; left untouched.
- **`pins` live:** `ioA out=00004020 in=00008000 dir=00009f9d die=0000e966
  pu=00008020 pd=00000824`; `ioB out=0 in=00000a76 dir=0000ffff
  die=0000fa76 pu=00000826 pd=0`; `ioC out=0 in=0000008f dir=0000ffff
  die=0000ff8f pu=00000006 pd=0`; `ioD out=00000018 in=00000004
  dir=0000ffc4 die=0000ffff pu=00000016 pd=0`; `pr in=03 dir=03 die=03
  pu=03 pd=00`.
- **Live RAM dumps:** `0x4a88` guard_cleared=1, raw1/raw2/changed/logical=0,
  scan_count=`0x2e5b`, pled_state=1; `0x7dd0` boot_run=0 boot_count=3
  rst_src=0x40; `0xd780` magic=`0x67375001` boots=3 rst_src=0x40
  last[0]=0x08 (stable) early=0.
- Console commands verified live (USART CDC open drains ring): `help`,
  `pins`, `eeprom`, `eedump <addr> <len>`, `dump <addr> <len>`, `reprobe`,
  `iicdiag`, `pa1 <0|1>`. The `boot` command was also verified live: it left
  CDC, re-enumerated as `4c4a:2342` `BR23UBOOT1.00`, and `vm-write` succeeded.
  `reset` via console and Home+Options combo/crash-loop guard across resets
  still need dedicated reboot tests.

## Second flash: key diagnostics image (2026-12-19)

The diagnostics image added raw key-change logging (`k1 != prev_k1 || k2 !=
prev_k2`, independent of debounce), `keys` (raw/accepted/changed/logical +
last scan snapshot) and `pa13 <0|1>` console commands, and exported
`g7_scan_pre`/`g7_scan_phases[5]`/`g7_scan_key2` from `g7_board_key_scan()`.
Build: `g7pro.bin` 58,888 B sha256
`9f9cd996bf10d64d2cea68c590f69726e2e0f809e5d321c2d0cee94a6d07dcdb`;
packed `g7pro-slot.bin` 427,959 B sha256
`657324ad68be8391659cd43584b44a61f43f07a7afa66f449a5944d97f666442`
(VERIFY OK). Flashed at SPI `0x86000` via UBOOT; re-enumerated as CDC
`3537:01ab` and stayed on PA1-low/EEPROM-good boot.

- **Boot (after flash):** `boot: rst_src=0x40 boots=1 run=1`,
  `guard: magic=0x67375001 cleared=0`,
  `eeprom: status=1 init_rc=0 present=1 timeouts=0`,
  `eeprom: sensor=02 6a a6 sentinel=1`, `usb: started=1 rc=0 open=0`,
  `keys: raw1=00000000 raw2=0 changed=00000000`, accepted/logical 0,
  `guard: stable after 300 scans` at 3.090 s.
- **Idle `keys` snapshot:** `raw1=00000000 raw2=0 chg=00000000 log=00000000`;
  `scan: pre=0010 p0=01e0 p1=01e0 p2=0180 p3=01e0 p4=07e0 k2=0000`.
  Decoded with `G7_KEY_PIN_*`: `pre=0x10` = PB11 high only (PA15/PR0/PB2/PB1
  low during the PA13-high pre-phase); all sampled matrix columns in phases
  1/2/4/5 are high (`p0/p1/p3=0x1e0`, `p4=0x7e0`; phase 3 samples only PB9/
  PC7 = `0x180`), so no pressed bits; key2=0 (PA11/PA2 low). This matches
  `raw1=0` and the emulator model.
- **`pins` / `pa13` live:** `pins` after boot showed ioA `out=00004000
  in=00008000 dir=00009f9d die=0000e966 pu=00008020 pd=00000824`,
  ioB `in=00000a76`, ioC `in=0000008f`, ioD `in=00000006`, pr `in=03`.
  `pa13 1`: `out=00006000 in=00000000` (PA13 high drives PA15 low outside
  scan); `pa13 0`: `out=00004020 in=00008000` (PA13 low leaves PA15 high).
  `keys` stayed idle in both cases because the scanner itself drives PA13
  high during the pre-phase and low for phase 5; this is consistent with the
  stock sequence, not a decoder issue.
- **Raw physical press capture (`live-keys-probe.txt`, after draining the
  ring with `--send keys`):** raw key transitions logged on the live unit:
  A → `raw1=0x4000` (bit14; logical ID9 `0x100`); LB → bit4 `0x10`
  (logical ID5); RB → bit5 `0x20`; L3 → bit6 `0x40` (logical ID7);
  R3 → bit7 `0x80` (logical ID8); View/Share → bit19 `0x80000`
  (logical ID14 `0x2000`); Menu/Options → bit20 `0x100000`
  (logical ID15 `0x4000`); Home/Xbox → bit18 `0x40000` (logical ID13
  `0x1000`); M → bit22 `0x400000` (not a logical ID, logical stays 0);
  one additional event `bit8=0x100` → logical ID17 `0x10000` (extra
  remappable slot; physical label open). Raw logging also showed the
  press/release edges before the 10-scan debounce emit, and `changed`/logical
  followed the debounce as in the emulator. B/X/Y (bits 15/16/17), D-pad
  bits 0..3 (previously captured under PA1-high) and the remaining extras
  still need a dedicated clean capture if physical labels matter; the stock
  bit map is authoritative for now.
- **Emulator regression:** local `pi32emu` now decodes the vendor halfword
  base+immediate family (`0xed50..0xed57`, witness `53 ed ef 0f` =
  `h[r14+-2] = r0`) and byte base+immediate family (`0xee50..0xee55`,
  witness `50 ee ee 0f` = `b[r14+254]`), with DEFECTS entries and tests;
  `cargo test -p pi32v2-emu --lib` = 100 passed, `scripts/g7.sh emu-test`
  PASS. Patch regenerated against baseline `f672701` at
  `probes/pi32emu-br23-irq.patch`.

## Next steps

1. **Live Stage-1 hardware verification (needs user + USB-C connection):**
   verify backup sha256 `e158b1b4…bc16`, `scripts/g7.sh pack`, verify
   `build/g7pro-slot.bin`, write SPI `0x86000` via UBOOT (`scripts/g7.sh
   vm-write` or cpc), then confirm on the live unit: PA5 PLED heartbeat, key
   raw/logical masks and pin polarity, Home+Options combo → UBOOT, crash-loop
   guard across resets, 24C64 EEPROM probe/sensor record/dump, and USB CDC
   enumeration (`3537:01ab`) + log console (`help`, `eeprom`, `dump`).
2. Stage-2: Bluetooth Classic composite HID (unified Report IDs `0x01`
   gamepad, `0x02` consumer, `0x03` keyboard, `0x09` mouse) on
   Windows/macOS/iOS; stateful QMK engine; drivers (`hjc_stick`,
   `hall_trigger`, IMU, rumble, RGB, flash store); WebHID/WebSerial config
   page.
3. Keep the stock dongle as fallback until the custom controller BT HID path
   is verified on both OSes.
