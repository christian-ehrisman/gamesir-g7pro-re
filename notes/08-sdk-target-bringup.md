# SDK-backed target bring-up (GameSir G7 Pro / BR23)

Status: `impl/g7pro-fw` cross-builds with the native macOS pi32v2 clang 23.1.7
toolchain and links clean-room startup/glue code against the prebuilt
`fw-AC63_BT_SDK` LLVM bitcode archive (`cpu/br23/liba/{system,cpu}.a`).
The image boots through `_start` → CRT → inlined `main`/`os_init`/
`g7_setup_arch` → `task_create(app_core)` → `os_start` in disassembly and
`pi32emu` (up to an emulator derived-form gap in `memory_init`).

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

Current ELF layout (after the `task_create` ABI cleanup):

| section | size | VMA | LMA / notes |
|---|---:|---|---|
| `.text` | `0x5104` | `0x01e000c0` | XIP app slot, stock entry |
| `.ram_code` | `0x36fc` | `0x02000000` alias | loaded from `0x01e051c4`; copied to physical SRAM `0x0` |
| `.data` | `0x2e4` | `0x36fc` | loaded from `0x01e088c0` |
| `.irq_stack` | `0x848` | `0x39e0` | 0x800 stack `0x39f0..0x41f0`, `boot_info` at `0x4200` |
| `.bss` | `0x4780` | `0x4240..0x89c0` | zeroed by CRT |
| `.mmu_tlb` | `0x1200` | `0x2c000` | `ram1`, NOLOAD |
| heap | `0x89c0..0x2bdc0` | ~143 KiB | ends before IRQ/MaskROM area |

`pi32v2-size` reports text 34816, data 740, bss 25032; `build/g7pro.bin` is
35556 bytes (sha256 `1a7759c0…f8d842` for the current build).

## Startup / CRT contract

Stock v2.55 startup (`0x1e000c0`) was used as the boot contract:

1. disable interrupts / move `sp=ssp` to the supervisor stack, preserve UBOOT's
   boot argument in `r0`, clear `icfg[9:8]` (`& 0xfffffcff`), call `main`.
2. Our `_start` (`src/target/startup.S`) does the same and calls `g7_crt_entry`.
3. `g7_crt_entry` (`src/target/crt_init.c`) copies `.ram_code` to physical
   SRAM `0x0`, copies `.data`, zeroes `.bss`/`.bss1`, stores the UBOOT arg in
   `g7_uboot_arg`, calls SDK `boot_info_init(boot_arg)` if non-zero, then
   `main()`.
4. `main` (`src/target/app_main.c`) calls `wdt_close`, `os_init`,
   `g7_setup_arch` (memory init, port init, clock/voltage/power init, tick and
   sys timers, IRQ handlers, CRC mutex), `task_create(g7_app_core_task,
   "app_core")`, `os_start()`, and falls into an `idle` loop.

Note: `g7_setup_arch` currently clears `icfg` before copying `.ram_code`
whereas stock clears it after the copy; revisit only if hardware bring-up
shows an issue.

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

- `task_create` in `system.a` is **2-arg** `(void (*task)(void *), const char *name)`
  at the library ABI, despite `include_lib/system/task.h` declaring
  `(task, p, name)`: disassembly compares `r1` against `task_info_table` names,
  then calls `xTaskCreate(r0=task, r1=name, r2=stack, r3=0, [sp]=prio,
  [sp+4]=handle)`. Our prototype/call now matches the library body.
- `.ram_code` is linked at the 25-bit SRAM alias `0x02000000` but loaded and
  executed at physical `0x0`. The SDK stores pointers into `.ram_code` (e.g.
  FreeRTOS idle task `prvIdleTask` at `0x02002278`, timer IRQ handler) in
  hardware/RTOS structures. `src/target/sdk_wraps.c` (`--wrap=request_irq`,
  `--wrap=xTaskCreate`) masks `0x02xxxxxx → 0x00xxxxxx` before forwarding to
  the real SDK functions.
- `syscfg_vm_init` and `syscfg_btif_init` are linked from `.syscfg.*.ops` but
  are **not called** by the current boot path. No flash-write or VM/BTIF code
  runs during this bring-up stage; preserving VM/BTIF/key_mac remains a
  requirement for any future syscfg enablement.

## Emulator smoke test

`pi32emu` does not map MaskROM helper stubs at `0x021127a4..`, so
`src/target/libc_shim.c` is linked only into `build/g7pro-emu.elf` (the linker
script uses `PROVIDE()` for MaskROM stub addresses so object definitions win).
The shim implements `memcpy/memmove/memset/memcmp/memmem/strlen/strcmp/strncmp/strcpy/strstr`;
the flashable `g7pro.elf` keeps the MaskROM stubs.

Run:

```sh
toolchains/pi32v2/pi32emu impl/g7pro-fw/build/g7pro-emu.elf \
    --steps 5000000 --grow --regs
```

Observed: `_start`, `g7_crt_entry`, `main` and SDK `memory_init` execute; the
run stops at `0x1e03cf6` (`h[++r3=0xde] = r10`), a vendor-derived halfword
pre-increment store for which `pi32emu` v0.4.0 has no p-code. This is an
emulator coverage limit, not a firmware fault; a local build/patch of the
emulator (or avoiding that codegen form) is needed for full dynamic boot
verification. Current static checks: all calls from the boot path resolve inside
the image or to MaskROM string helpers; no flash-write/syscfg path is reached.

## Next steps

1. Add a minimal safe board bring-up: PA5 PLED heartbeat via SDK GPIO only
   after confirming pins/API against stock, then an optional debug UART/log
   ring; keep host tests green.
2. Confirm board map on the live unit non-invasively when hardware work is
   requested.
3. Port drivers incrementally: buttons, triggers (ADC), sticks (UART2 hjc723),
   IMU (I²C), rumble (MCPWM), SPI1 RGB, flash store, USB composite HID,
   Bluetooth Classic HID composite.
