# 09 — Course corrections: high-leverage pivot checklist

Source: user critique after the stock RE / SDK bring-up phase. The five
corrections below are tracked in the suggested pivot order. Checkboxes reflect
the repo state at the last commit; update them as work lands.

## Pivot order

- [x] **1. Prove `btstack.a` + `btctrler.a` link with macOS `pi32v2-clang`
  23.1.7** (or decide to fall back to the JieLi Linux toolchain).
- [x] **2. Stop investing in `pi32emu` peripheral models** after the key-scan
  commit; automate the existing smoke test instead.
- [x] **3. Build and verify the flash packer offline** before any hardware
  write (`mkimage.py` adaptation, stock extract → rebuild byte-identical).
- [x] **4. First hardware flash = safety nets + USB CDC log + raw button/EEPROM
  dump** (Stage-1 smoke image). Flashed 2026-12-19 via UBOOT slot B;
  live CDC `3537:01ab`, EEPROM present (`02 6a a6`), PA1 root cause found.
- [ ] **5. BT Classic composite HID** (keyboard/mouse/consumer/gamepad), then
  the reusable drivers (`hjc_stick`, `hall_trigger`) and the stateful QMK engine.

---

## 1. Reuse `c2-open-firmware` / real SDK build + headers

**Status: link decision resolved (done).** No need to switch to the JieLi
clang 4.0.1 Linux toolchain or a VM/Docker build.

What was done:

- Compile the real SDK `apps/hid/config/*.c` units (8 files) with clang 23
  using the defines/includes from `apps/hid/board/br23/Makefile` plus the
  Linux toolchain's `pi32v2/include` libc headers. These provide the exact HID
  demo config constants (`config_btctler_modules`, etc.) and log tags instead
  of hand-copied values.
- Compile SDK `cpu/br23/adc_api.c` as the one non-config source unit the
  prebuilt libraries expect from the app (`adc_sample`,
  `adc_value_to_voltage` referenced by `btctrler` `analog.c`). It needs the
  compatibility define `_ABS(x)=__builtin_abs(x)` under clang 23.
- Link the real prebuilt LLVM bitcode archives natively with
  `pi32v2-ld.lld`: `system.a`, `cpu.a`, `btctrler.a`, `btstack.a`,
  `update.a`, `crypto_toolbox_Osize.a` + `libclang_rt.builtins.a`.

Link-order / glue findings:

- **`btctrler.a` must come before `btstack.a`.** `btctrler.a(ll_keys.c.o)`
  has weak definitions of `ll_generate_dh_key` and
  `ll_read_local_p256_public_key`; `btstack.a(mesh_hci.c.o)` has strong
  definitions. With `btstack.a` first, the archive group scan pulls
  `mesh_hci.o`, dragging in mesh code and undefined mesh log tags /
  `sys_memcpy_swap`. With `btctrler.a` first the weak keys resolve and
  `mesh_hci.o` is never extracted (0 references in the map).
- `btstack.a(btstack_task.c.o)` has a weak undefined hook `ble_profile_loop`;
  with no definition its address becomes 0, which is out of `LONG_JUMP_23M2`
  range from code0. `sdk_stubs.c` supplies a weak empty definition (Stage 2
  app profile loop can override it).
- `le_controller_init` is not called by the HID app; forcing it with
  `-u le_controller_init` pulls `hci_ll_cmds.c.o`/`vendor_manager.c.o` and an
  unresolved `hci_add_cmd_handler` (not defined anywhere in the SDK source or
  libs). `btstack_init` is the correct app entry root.

`make -C impl/g7pro-fw bt-link-check` result (1M steps not relevant; link
only):

| ELF | text | data | bss | app-slot limit |
|---|---:|---:|---:|---:|
| `build/g7pro-bt.elf` (full `btstack_init`) | 162,512 | 2,628 | 32,552 | `0x5FA04` = 391,684 |

Key symbols present: `btstack_init=0x01e138ba`, `btctrler_task=0x01e00fe4`,
`hci_controller_init=0x01e02078`, `btstack_task_init=0x01e135e2`,
`btstack_task=0x01e1395c`, `btstack_code=0x01e13148..0x01e1b3cc`. Full BT
stack fits the stock app slot with ~229 KiB spare.

Remaining (lower priority): make G7 Pro a `c2-open-firmware` board target or
keep the current clean-room Makefile glue; switch remaining hand-declared SDK
externs/structs in `app_main.c`/`board.c` to real SDK headers as drivers are
ported; borrow Apache-2.0 c2 drivers/patterns where useful (`hjc_stick.c`,
`hall_trigger.c`, `jl_iic.c`, `qmi8658.c`, `eeprom24.c`, `ws2812_spi.c`,
`erm_rumble.c`, `gp_bt.c`, `gp_usb.c`, `gp_log.h`, `patch_sdk.py`).

## 2. Flash safety before the first hardware write

**Status: Stage-1 diagnostics image flashed and running live (2026-12-19);
safety nets, USB CDC console, PA1 polarity fix, read-only EEPROM and raw
key-change diagnostics confirmed on hardware. Remaining live checks:
B/X/Y and remaining extra-paddle label capture, Home+Options combo → UBOOT,
crash-loop guard across resets, `reset` command, PLED heartbeat visual,
flash readback.**

Facts already confirmed:

- The UBOOT entry combo is in stock `app.bin` at `0x1e0c190..0x1e0c1ee`, not
  MaskROM: loop ≤ 50 checks `b[0x146]==6 && b[0x158]!=1`,
  `(key1 & 0x140000)==0x140000` (`G7_KEY1_OPTIONS|G7_KEY1_HOME`, key1 bits 20+18)
  and `0x1e05fe0()!=0`, logs `"user enter usb updata mode\n"` (`0x1e2a763`),
  then `0x1e09286`/`0x1e52b20` hang.
- Stock app slot B starts at flash `0x86020`; area SFC key `0x4317`,
  base = area start.
- c2 reference patterns: `boards/c2/board_c2.c` (early UBOOT combo +
  `c2_enter_isp`), `boards/dongle/board_dongle.c` + `patch_sdk.py`
  (`.dg_noinit`, `dg_guard_boot`, breadcrumb).

Checklist:

- [x] Earliest-possible combo check → `nvram_set_boot_state(2)` + soft reset,
  right after `port_init()` and before clocks/RTOS. Implemented in
  `g7_board_isp_combo()`/`g7_request_isp()` (`src/target/board.c`,
  `app_main.c`); emulator combo run passes with `g7_isp_reason=1`. Hardware
  polarity still to confirm.
- [x] Crash-loop guard in `.noinit` RAM: magic-tagged counter at the start of
  `setup_arch()`, cleared once the app is alive ~3 s; ≥3 failed boots → UBOOT.
  Implemented as `.g7_noinit` (`g7_nv`, magic `0x67375001`, breadcrumbs),
  stable clear at 300 scans; emulator asserts `boots=1 run=1` then
  `guard_cleared=1`.
- [x] USB CDC `boot` command (via `gp_log`-style CDC interface). Implemented
  in `src/sdk_usb/` (VID `3537`, PID `01ab`, CDC ACM) + `g7_log.c` command
  console (`help`, `boot`, `reset`, `eeprom`, `eedump`, `dump`, `pins`,
  `keys`, `reprobe`, `iicdiag`, `pa1`, `pa13`); emulator verifies USB start
  path and ring; live unit enumerates as `3537:01ab`, console commands work,
  and `boot` was verified live by re-enumerating as `4c4a:2342` UBOOT before
  a slot-B `vm-write`.
- [x] Dump the 24C64 I²C EEPROM (stock reads `0x1840`) before any I²C writes.
  Read-only `src/target/g7_eeprom.c`: probe, 3-byte sensor record `0x1840`
  read, on-demand 8 KiB dump into `g7_eeprom_dump_buf` via `eeprom` command;
  no write path exists. Emulator covers the ABSENT negative path; live unit
  reports `status=1 init_rc=0 present=1 timeouts=0`, sensor `02 6a a6`,
  `eedump 0x1840 16` = `02 6a a6 ff ...` (PA1 must be low; see notes/08).
- [x] RP2040/Pico USB_KEY injector firmware + no-solder wiring/procedure added at `tools/usbkey-pico/` (prebuilt standard + GP0/GP1-header UF2s local, gitignored); Arduino Mega reference remains in `third_party/c2-open-firmware/tools/usbkey-mega2560/`. The user's Pico USB-A header is wired `GP0=D+, GP1=D-, pin40=VBUS, pin38=GND` (Pico-PIO-USB style): use the `gp0-gp1` UF2, add `GP2->1k->D+` and `GP3->1k->D-`, keep the PC host on the same tapped bus, and do not tie pin 40 VBUS into the tap.
- [ ] Verify backup hash `e158b1b4…bc16` before any write; never write flash
  without it. (Packer/tooling checks it; first live write at SPI `0x86000`
  used sha256-verified `g7pro-slot.bin`, chip key `0x4317`.)
- [x] Standalone/inline Pico BR23 updater adapted from MIT FM-1 Transporter at
  `tools/pico-br23-flasher/` (USB_KEY recovery + PIO USB host + on-board
  loader/image store + LoaderV2 auto-flash) with host tool `tools/g7p.py`
  (backup/loader hash guards, padded sector staging, progress polling) and
  `docs/`. Builds clean and 14 host protocol/header/CRC tests pass
  (`c17e4886…7a629` UF2); hardware validation pending. Details in
  `notes/05-hardware-update-path-and-backup.md`.

## 3. Stop `pi32emu` peripheral expansion; thin hardware vertical slice

**Status: emulator expansion paused, smoke test automated; offline packer done
and verified; Stage-1 hardware smoke/diagnostics images flashed and
live-verified for USB CDC, PA1 polarity, EEPROM, idle scan and raw key
transitions.**

- [x] `make -C impl/g7pro-fw emu-test` (tool: `impl/g7pro-fw/tools/emu_smoke.py`)
  builds `g7pro-emu.elf`, runs the patched `pi32emu` for 4M steps, and
  asserts exit 0 (no trap), `irqs > 0`, `xTickCount >= 300`, raw key1/key2
  match injected words, scan count > 0, debounced logical mask
  `0xc00fffff`, PLED heartbeat phase, guard/boot state, EEPROM negative path,
  USB start path and required 4 KiB log-ring lines; a second combo run asserts
  `g7_isp_reason=1`. Current run: `ticks=409, irqs=1616, scans=399,
  log_head=520, log_task_ticks=403, dropped=0`.
- [x] `pi32emu` regression fixes landed: halfword base+immediate family
  (`0xed50..0xed57`, witness `53 ed ef 0f` = `h[r14+-2] = r0`) and byte
  base+immediate family (`0xee50..0xee55`, witness `50 ee ee 0f` =
  `b[r14+254]`), with DEFECTS entries and tests; `cargo test -p pi32v2-emu
  --lib` = 100 passed; `probes/pi32emu-br23-irq.patch` regenerated against
  baseline `f672701`.
- [x] **Offline packer done:** `impl/g7pro-fw/tools/g7image.py` (clean-room
  adaptation of `c2-open-firmware/fw-re/mkufw.py` + `jl.py`, Apache-2.0)
  replaces `app.bin` inside active slot B in place, keeping all stock offsets
  and data (boot chain, triple headers, top entries, cfg_tool.bin at
  `0x5fac4`, VM/PRCT/BTIF, `tone` area, `eq_cfg_hw.bin`) intact. What it
  updates:
  - `app.bin` sub-entry: new `size`/`dcrc`; leftover old app space up to
    `cfg_tool.bin` padded with `0xFF`; app offset stays `0xC0` (XIP
    `0x1E000C0`).
  - `app_area_head` dcrc = crc16(plain area bytes `[32:0x5fe48]`).
  - whole slot-B SFC stream re-encrypted (key `0x4317` from area start
    `0x86020`, `0x68797` bytes covering app area + chained `tone` area +
    `eq_cfg_hw.bin`) and dirhead at `0x86000` re-encoded (key `0xFFFF`,
    `dcrc=crc16(plain stream)`, `off=crc16(encrypted stream)`, `size=0x68797`).
  - Verified: stock `verify` passes, stock roundtrip with its own `app.bin`
    is **byte-identical** (`1048576` bytes), packing current
    `build/g7pro.bin` (56,520 B) verifies every CRC and app sha256
    `77b86f6f…4996`, all bytes outside `[0x86000,0xee7b7)` are identical to
    the stock backup, and a second roundtrip of the packed image is
    byte-identical. Negative checks: oversized app, wrong stock sha256, and
    a 1-byte corruption are all rejected.
  - Entry points: `scripts/g7.sh image-check` (stock verify + roundtrip +
    pack + verify), `scripts/g7.sh pack` → `build/g7pro-flash.bin` (full
    1 MiB) and `build/g7pro-slot.bin` (427,959 B = dirhead+stream, to write
    at SPI `0x86000` via UBOOT; also requires stock backup sha256
    `e158b1b4…bc16`).
- [x] Stage-1 hardware smoke/diagnostics image: safety nets (§2) + PA5 PLED +
  USB CDC debug log + raw GPIO/P33 button printout + `keys`/`pa13` console
  commands (confirm pins/polarities/key2/extra paddles, dump EEPROM).
  Diagnostics build (`build/g7pro.bin` 58,888 B sha256 `9f9cd996…dcdb`,
  `build/g7pro-slot.bin` 427,959 B) **flashed 2026-12-19**; live CDC
  `3537:01ab`, boot log (`boots=1 run=1 rst_src=0x40`, guard stable 300
  scans), EEPROM `02 6a a6`, PA1 low, idle `scan` snapshot, raw key events
  (A bit14, LB/RB/L3/R3, View/Menu/Home, M bit22, extra bit8) verified;
  `boot` command re-enumerated as UBOOT. Remaining: clean B/X/Y + extras
  label capture, combo, console `reset`, crash-loop guard across resets,
  PLED visual, flash readback (notes/08).
- [ ] Stage-2: Bluetooth Classic Composite HID (buttons → keyboard + mouse +
  consumer + gamepad) on Windows/macOS/iOS before rumble/RGB/IMU/Hall curves;
  then bolt on `hjc_stick`, `hall_trigger`, QMK engine.

## 4. Stop stock-parity drift; focus QMK + Windows/macOS/iOS

**Status: not started (still stateless single-layer input).**

- [ ] Stateful, time-stamped (`tick_ms` + press/release events) pure-C
  host-tested QMK engine: `MO`/`TG`/`LT` layers, tap-hold (`MT`/`LT` with
  tapping term), multi-button combos, timed macros, one-shot mods,
  stick/gyro→mouse velocity integration. `g7_map_input` is currently
  stateless/single-layer (`G7_TARGET_LAYER` unimplemented).
- [ ] Unify BT HID Report IDs for every top-level collection in one SDP
  descriptor: gamepad `0x01`, consumer `0x02`, keyboard `0x03`, mouse `0x09`
  (stock composite uses `0x03/0x02/0x09` while `g7_hid_desc_gamepad` has no
  Report ID).
- [ ] OS identity quirks: macOS Keyboard Setup Assistant; iOS ignores generic
  non-MFi gamepads — plan recognized DS4/Switch/Xbox BT identity with
  per-mode MACs/bonds, or BLE HOGP via SDK `ble_hogp.c`.
- [ ] Driver-free WebHID/WebSerial config page (like
  `c2-open-firmware/tools/c2cfg.html`).

## 5. Workflow / tooling tighten-ups

- [x] Automated `make emu-test` assertions (see §3).
- [x] `bt-link-check` target proves real SDK BT stack link/size.
- [ ] Stop hand-declared SDK externs/structs; include real SDK headers
  (`include_lib/...`) as the target code grows (note verified ABI facts in
  `notes/08-sdk-target-bringup.md` where SDK headers are inconsistent).
- [ ] Keep the stock dongle as fallback via a c2 `boards/dongle` firmware
  bridge.
