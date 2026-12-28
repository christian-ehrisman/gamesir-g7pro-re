# Stage-2 Classic BT composite HID — target integration plan

Status: Slices A, B and C done, plus post-Slice-C bring-up fixes verified
in the emulator (live flash pending hardware availability). Slice A:
preinclude, Makefile preinclude wiring, linker `.sys_event.*.handler` KEEP,
`sdk_glue.c` `sys_event` stack 512 + `update` task. Slice B: `src/sdk_bt/*`
(HID user transport, EDR glue, SDP/pool config, `g7_bt.c`), `include/g7_bt.h`,
`src/target/g7_bt_emu.c`, Makefile `SDK_BT_OBJS` wiring. Slice C:
`app_main.c` engine/unified-HID report send wiring + `hidtest`, `g7_log.c`
`bt`/`hidtest` console forwarding. Host core committed at `58a25cc`
(`g7_hid` unified Report IDs + `g7_engine` QMK-style engine). This note is the
durable handoff for the target-side work so it does not need to live in chat
context.

Slice B notes: `hid_diy_set_sendbuf_size(u16)` returns `int` (nonzero ok, 0
refused); `syscfg_read()` returns bytes read (6 = ok).

### Post-Slice-C bring-up fixes

- **SDK log mutex:** first live Stage-2 boot hung at `g7_bt_step=0x102` inside
  `sdfile_init()` (and earlier at `0x201` in `syscfg_tools_init()`) because
  the SDK initcall's first `log_print()` blocked forever on the zeroed
  `os_mutex_pend(&log_mutex, 0)`. Stock startup calls `log_early_init()` before
  any SDK logging; `g7_setup_arch()` now calls `log_early_init(1024)` right
  after `memory_init()`.
- **Early sys clock / USB coexistence:** `clk_early_init()` now boots at
  **24 MHz** (`PLL_BT_OSC`, 24 MHz in/out) instead of 96 MHz, matching stock
  BR23 SDK `setup.c` (`TCFG_CLOCK_SYS_HZ=24000000`) and standard HID boards.
  FreeRTOS programs `TTMR_PRD = clk_get("sys")/100 - 1` once at scheduler start
  and BR23 USB/BT 48 MHz comes from the independent PLL48M, so there is no
  runtime 96→24 MHz `clk_set()` switch that would slow the 10 ms tick 4x or
  kill an active USB CDC link. `g7_bt_start()` compares `clk_get("sys")` to
  `BT_NORMAL_HZ` and only calls `clk_set()` if different (also avoids
  `clk_set`'s unseeded `last_clk` cache doing a pointless switch).
- **Early IRQ stack collision:** the real BR23 ROM/UBOOT enters the app in
  user mode (`_user_mode` at `0x110ff4` via `rti`; `Run_App` at `0x111c1e`
  clears `icfg` bit 8 and `cli`), so `sp` (USP) and `ssp` are distinct stack
  roles. Stock `_start` points both at `0xe210` and leaves interrupts closed
  until FreeRTOS's first task launch (`pvPortSwitch` assigns `usp=task stack`,
  `sp=ssp`, `sti`, `rti`). Our early `g7_irq_global_enable()` at the end of
  `g7_setup_arch()` opened tick IRQs before that switch, so IRQ entry saved
  USP and switched `sp=ssp` onto the same stack, overwriting active boot
  frames. Fixed in firmware without moving the enable: linker defines
  `_cpu0_boot_stack_end = _cpu0_sstack_end - 0x400`; `startup.S` sets
  `ssp = _cpu0_sstack_end` and `sp = _cpu0_boot_stack_end`. Boot/user stack
  occupies the lower 0x400 bytes pre-scheduler; after first task launch the
  boot stack is dead and supervisor can use the full 0x800-byte region.
- **pi32emu word-immediate-store fix:** local `cache/pi32emu-src` commit
  `39564e0` decodes the `0xea40..0xea7f` word immediate-store family and fixes
  the raw `imm1625` write (`40 ea 50 c1` etc.), unblocking `switch_to_hrc`.
  101 `pi32v2-emu --lib` tests pass; patched patch file
  `probes/pi32emu-br23-irq.patch` regenerated (1967 lines).
- **Emulator step budget:** at 24 MHz + `TICK_DIV=100`, ticks fire 4x as often
  per emulated instruction as at 96 MHz; `tools/emu_smoke.py` default is now
  **7,500,000 steps** (normal run `ticks=3097 irqs=9242 scans=374
  log_head=546 log_task_ticks=3067`, 0 drops; early-ISP check 100k steps).

Slice C verification (updated after UBOOT-combo hardening): host `make test`
all 8 suites pass (12, 43, 126, 64, 55, 421, 95, 73 checks); `make fw` text
153,244 / data 2,728 / bss 48,048; `emu-fw` text 43,204 / data 716 / bss
31,536; `emu-test` PASS normal (required log lines, no drops) + early-ISP
PASS; `bt-link-check` clean; `pack` / `image-check` VERIFY OK (write at SPI
0x86000). Artifacts:
`build/g7pro.bin` 155,972 B sha256
`d53afef9922099d51a39f2232d8b39a55e1d0776429026e30fa9289450cf2bda`;
`build/g7pro-slot.bin` 427,959 B sha256
`01f18db57d201be640529c831aeeaa9de7130c77baa484d55a332011fd113eaf`;
`build/g7pro-flash.bin` sha256
`1f32bdd69117669d0c1d1557dd8c12b7037edb00d286c46489576cdc4f1b6ec6`.
The combo hardening applies the full stock board pin init (PA1 low, PA14
high, key pins/pull-ups) plus PA13-high phase-3 setup in
`g7_board_isp_combo()`, and adds a runtime 30-scan Home+Options check in the
app main loop. Live hardware wire-up verification is next (controller
currently on CPC as Code 43 `VID_0000&PID_0002`; true power-off + hold combo
required before flashing).

## Goal

On-device Classic Bluetooth HID (EDR) exposing the unified descriptor
(`g7_hid_desc_unified[246]`, RIDs: 1 gamepad, 2 consumer, 3 keyboard, 9 mouse)
driven by `g7_engine`, alongside existing USB debug CDC.

## Files to add

- `include/sdk_bt/g7_sdk_bt_preinclude.h`
  - `#include "board_config.h"` first, then `#undef/#define`:
    `TCFG_USER_BLE_ENABLE=0`, `TCFG_USER_EDR_ENABLE=1`,
    `USER_SUPPORT_PROFILE_HID=1`, `USER_SUPPORT_PROFILE_PNP=1`.
  - Include it from `include/sdk_usb/g7_sdk_usb_preinclude.h`.
- `src/sdk_bt/g7_edr_hid_user.c` (adapted from SDK Apache-2.0
  `apps/hid/modules/bt/edr_hid_user.c`)
  - `HID_SEND_MAX_SIZE (2+80)`, `HID_TMP_BUFSIZE ((2+HID_SEND_MAX_SIZE)*4)`.
  - Remove all SDK logging/putchar/put_buf.
  - `user_hid_init` registers callback; calls `hid_sdp_init`/`cbuf_init` only
    when `!hid_run`.
  - Message case 1 (connect): set channels, clear `bt_send_busy`, cbuf_init.
  - Case 2: clear channels, `bt_send_busy`, cbuf_init.
  - Case 3 (completion): `user_hid_send_ok_callback` if channel matches.
  - `edr_hid_send_unstick()` clears `bt_send_busy`.
  - Export `volatile int g7_hid_send_err` / `volatile u32 g7_hid_send_errs`,
    set in `user_hid_send_data` on nonzero `user_send_cmd_prepare`.
  - RID-aware `hid_ctrl_data_parse_hook` GET_REPORT replies in static
    `u8 hid_respone_buffer[16]`: `[0]=0xA1`, `[1]=RID`, zero payload; reply
    len RID1→12, RID2→6, RID3→14, RID9→9; sets `*respond_buf_ptr`.
  - Keep `REGISTER_LP_TARGET(hid_user_target)`,
    `sdp_callback_remote_type`, `edr_bt_evnet_post`,
    `__change_hci_class_type`,
    `edr_hid_data_send_ext(report_type, report_id, data, len)` (calls
    `bt_comm_edr_sniff_clean()`, returns 0 queued / 1 not connected /
    2 >80 / 3 queue full), `edr_hid_data_send` (0xA1),
    `edr_hid_is_connected/busy`, `edr_hid_tx_buff_is_ok` (no putchar),
    `user_hid_set_icon/ReportMap`, `user_hid_disconnect/enable/exit`, sleep
    target; drop unused test send.
  - Keep externs `hid_diy_regiest_callback`, `hid_sdp_init`,
    `lmp_private_get_tx_remain_buffer`.
- `src/sdk_bt/g7_comm_edr.c` (adapted from SDK Apache-2.0
  `apps/hid/modules/bt/app_comm_edr.c`)
  - EDR-only includes; `SNIFF_ENABLE 0`; helper `g7_sniff_param()` returning
    `sniff_param_info ?: &edr_default_sniff_param`.
  - Make `bt_comm_edr_status_event_handler` non-static; remove logs/printf_buf
    /HFP/MAP/audio/rcsp/charge/BLE logic; replace `ASSERT` with safe guards
    (`conn_cnt` clamp ≤2; `btstack_edr_start_before_init` `!cfg` return).
  - Keep `edr_default_sniff_param` (MODE DEF, cnt 1, 800/100/4/1/1000,
    check 1000), `__set_user_ctrl_conn_num(1)`,
    `__bt_set_update_battery_time(0)`, `__set_page_timeout_value`,
    `__set_super_timeout_value`, `__set_simple_pair_param`,
    `__set_simple_pair_flag`, `user_hid_set_icon`, `user_hid_set_ReportMap`,
    `user_hid_init(NULL)`.
  - `btstack_edr_start_after_init`: `lmp_sniff_t_slot_attemp_reset` if
    `sniff_support_reset_anchor_point`; `sys_auto_sniff_controle(1, NULL)`.
  - CONNECTED copies `bt->args` (6 B) to `edr_remote_address`; disconnect
    resets `negotiation_sniff_interval_offset=0`.
  - SNIFF_STATE_UPDATE: `sys_auto_sniff_controle` +
    `sys_s_hi_timer_modify(edr_hid_timer_handle, get_app_sniff_interval())`.
  - Vendor test path: `set_remote_test_flag(0); cpu_reset();`.
  - PIN/confirmation: `bt_send_pair(1)`.
  - `bt_connect_phone_back_start` → `connect_last_device_from_vm()`;
    `bt_wait_phone_connect_control[_ext]`; `bt_comm_edr_sniff_clean`;
    `bt_comm_edr_mode_enable`; `bt_comm_edr_get_remote_address`;
    `sys_auto_sniff_controle`; `bt_sniff_param_hook`; weak
    `sniff_negotiation_hook`; `get_app_sniff_interval`;
    `btstack_edr_exit` → `bt_wait_phone_connect_control_ext(0,0)`,
    `user_hid_exit()`, `btstack_exit()`. Omit trailing MAP/HFP code.
- `src/sdk_bt/g7_profile_config.c` (adapted from SDK Apache-2.0
  `apps/hid/config/lib_profile_config.c`)
  - Writable `sdp_pnp_service_data_hid` and `hid_sdp_info_config`.
  - `g7_sdp_set_identity(vid, pid, version, name)`: set
    `{vid_private, pid_private, ver_private, service_name=(char*)name}` and
    loop `for (i=0; i+5 < sizeof(sdp_pnp_service_data_hid); i++)` matching
    `p[i]==0x09 && p[i+1]==0x02 && p[i+2]>=1 && p[i+2]<=3 && p[i+3]==0x09`,
    writing `p[i+4]=v>>8; p[i+5]=v&0xff`.
  - Defaults: VID `0x3537`, PID `0x1022`, version `0x0255`, subclass `0x08`,
    names `GameSir G7 Pro` / `Gamepad` / `GameSir`.
  - `sdp_make_hid_service_data[0x300]`, `sdp_make_pnp_service_data[0x60]`,
    `hid_profile_support=1`, PNP handle `0x1000A`, HID handle `0x00010006`.
  - `hid_sdp_init` calls `sdp_diy_set_config_hid_info` then
    `sdp_create_diy_hid_service`; no printf.
  - Keep all pool/config symbols (classic stack, 672/692/70 pools since
    `CONFIG_TRANSFER_ENABLE` defined; accessors `get_bredr_pool_addr`,
    `get_le_pool_addr`, `get_l2cap_stack_addr`, `get_profile_pool_addr`;
    `hid_conn_depend_on_dev_company=2`, `sdp_get_remote_pnp_info=0`,
    `a2dp_mutual_support=0`, `more_addr_reconnect_support=0`,
    `more_avctp_cmd_support=0`, `hci_inquiry_support=0`,
    `btstack_emitter_support=0`, `adt_profile_support=0`,
    `pbg_support_enable=0`, `more_hfp_cmd_support=0`); omit `app_le_pool`
    when BLE=0; replace `ASSERT` with safe returns/NULL.
- `include/g7_bt.h` (stdint-only, SDK-header-safe): `g7_bt_start`,
  `g7_bt_poll`, `g7_bt_send`, `g7_bt_connected`, `g7_bt_busy`,
  `g7_bt_console_cmd`, counters/status, `g7_bt_test_req`.
- `src/sdk_bt/g7_bt.c`
  - Local `BT_CONFIG bt_cfg` (packed: `edr_name[32]`, `mac_addr[6]`,
    `rf_power`, `dac_analog_gain`, `mic_analog_gain`, `u16
    tws_device_indicate`, `tws_local_addr[6]`; rf_power=10, dac=25, mic=7,
    tws_indicate=0x6688), `bt_get_mac_addr`, `bt_set_mac_addr`,
    `bt_get_local_name`, `bt_set_local_name(name,len)` (bounds + NUL guard),
    `bt_get_pin_code` ("0000"), `bt_get_tws_device_indicate`,
    `bt_get_tws_local_addr`, `bt_get_vm_mac_addr`. Add `lp_winsize`
    `{480,160,100,140,0}` only if linker demands it.
  - MAC from `syscfg_read(CFG_BT_MAC_ADDR=102, ..., 6)` if valid (non-zero,
    not all-`0xFF`) else fallback `{0x02,'G','7','P','R','O'}`; **no flash
    writes**. Default name `"GameSir G7 Pro"`.
  - SDK initcall runner: run early (`sys_event_init`, `sdfile_init`),
    platform (`syscfg_tools_init`), init, module, late (`check_otp_data`,
    `sdk_meky_check`) arrays; **not** SDK `board_init()` or `app_core_init()`.
    Must run before `syscfg_read(CFG_BT_MAC_ADDR)`.
  - Init sequence: run initcall arrays (now with `g7_bt_step` progress markers
    `0x101..0x600`); `clk_set("sys", BT_NORMAL_HZ)` only if `clk_get("sys")`
    differs (boot already at 24 MHz); `sys_clk = clk_get("sys")`;
    `bt_pll_para(TCFG_CLOCK_OSC_HZ, sys_clk, 0, 0)`;
    `g7_sdp_set_identity(0x3537,0x1022,0x0255,"GameSir G7 Pro")`;
    `btstack_edr_start_before_init(&cfg,0)`;
    `user_hid_init(g7_bt_hid_output)`; `bt_set_local_name(name, strlen)`;
    `btstack_init()`; then `user_hid_regiser_wakeup_send(g7_tx_done)` and
    `hid_diy_set_sendbuf_size(2+80)` (nonzero = success, 0 = refused).
  - `edr_init_cfg_t`: class `BD_CLASS_GAMEPAD` (`0x002508`), page_timeout
    8000, super_timeout 8000, io_capabilities 3, authentication_req 2,
    oob_data 0, passkey_enable 0, `sniff_param=&g7_sniff_param`
    (MODE_ANCHOR, cnt 1, max 16, min 16, attempt 2, timeout 1, check 200),
    `report_map=g7_hid_desc_unified`,
    `report_map_size=G7_HID_DESC_UNIFIED_LEN`.
  - `SYS_EVENT_HANDLER(SYS_BT_EVENT, ...)` (pri 4):
    `bt_comm_edr_sniff_clean()` first; CON_STATUS + `BT_STATUS_INIT_OK` →
    log init ok, `btstack_edr_start_after_init(0)`, reconnect via
    `bt_connect_phone_back_start()` else `bt_wait_phone_connect_control(1)`,
    set ready, do not forward INIT_OK; other CON_STATUS → status handler;
    HCI_STATUS → track `acl_up` from `HCI_EVENT_CONNECTION_COMPLETE` success
    / `DISCONNECTION_COMPLETE` or failed connect, then
    `bt_comm_edr_hci_event_handler`.
  - `g7_bt_send(rid, payload, len)`: payload excludes RID; check connected,
    `len <= 80`, `!edr_hid_is_busy()`, wrap
    `vTaskSuspendAll()/xTaskResumeAll()` around
    `edr_hid_data_send(rid, payload, len)`; returns 0 queued / 1 not connected
    / 2 too long / 3 queue full / 4 busy; update counters/errors/tx in-flight
    timestamp via `jiffies_msec()`.
  - Safety nets (from c2): HID retry `USER_CTRL_HID_CONN` every 1500 ms up to
    3 tries when ACL up without HID, then `USER_CTRL_DISCONNECTION_HCI`; tx
    stall watch (20 s with >50 sends and no completion → disconnect; auto
    reconnect 1 s after recovery drop); unstick busy after 250 ms
    (`edr_hid_send_unstick`); quiet run-up log only.
  - `g7_bt_console_cmd(const char *cmd)`: `bt` status lines (`ready/conn/acl/
    busy/sent/errs/last/events/retry/drop/unstick/mac/name`, split ≤96 B);
    `hidtest <rid>` sets exported `volatile uint32_t g7_bt_test_req`.
  - No-op `g7_bt_hid_output` (ignore HIDP header `0xa2` or
    `(p[0]&0xf0)==0x50`).
- `src/target/g7_bt_emu.c`: stub for host/emulator build, same API, no SDK
  init/BT hardware; `g7_bt_console_cmd` returns usage.

## Makefile / linker / glue changes

- `Makefile`:
  - All `sdkcfg` units + local `sdk_bt` units compile with BT preinclude;
    add `-Iinclude` to `CFLAGS_SDK_CONFIG`.
  - Remove `lib_profile_config` from `SDK_CONFIG_NAMES`.
  - Add `SDK_BT_OBJS` (`g7_edr_hid_user.o`, `g7_comm_edr.o`,
    `g7_profile_config.o`, `g7_bt.o`); target links it, emulator links
    `g7_bt_emu.o` instead and omits `SDK_BT_OBJS`.
  - `bt-link-check` includes `SDK_BT_OBJS`.
  - Force clean rebuild of `sdkcfg/*.o` (BLE flips 1→0).
- `ld/br23-g7pro.ld`: add `KEEP(*(.sys_event.pri.handler))` (wider
  `.sys_event.*.handler`) inside `_sys_event_handler_begin..end`.
- `src/target/sdk_glue.c`: bump `sys_event` task stack ≥512; add
  `{"update",1,0,512,0}` task entry.
- `src/target/app_main.c`:
  - After board/EEPROM/USB/log setup: initcall runner + `g7_bt_start()`;
    log result once.
  - `g7_engine_init(&g_engine, G7_ENGINE_TAPPING_MS)`;
    `g7_engine_load_profile(&g_engine, 0, &g_profile)`.
  - Per tick after debounce: map accepted logical IDs 1..32 to `g7_input_t`
    buttons: 1..4 dpad up/down/left/right → `G7_BTN_DPAD_*`; 5 LB, 6 RB, 7 LS,
    8 RS, 9 A, 10 B, 11 X, 12 Y, 13 Home, 14 View, 15 Menu, 16 Share,
    17/18/31/32 → `G7_BTN_L4/R4/L5/R5`; axes zero/centered; optional
    TRIGGER1/2 (IDs 19/20) → `lt/rt=255`; call
    `g7_engine_tick(&g_engine, (uint32_t)jiffies_msec(), &in, &out)`.
  - `g7_bt_test_req` → ~200 ms override (RID1 A press, RID2 consumer 0xCD,
    RID3 key usage 0x04, RID9 dx=20).
  - Encode 4 reports via `g7_hid_*_report` (RID in `buf[0]`; send `buf+1` with
    payload len 10/12/4/7 via `g7_bt_send(rid,...)`); track last-sent buffers
    and `have_sent`; send changed report when connected/not busy; keep dirty
    on failure/busy; clear `have_sent` on disconnect to re-send on reconnect;
    call `g7_bt_poll(now_ms)`.
  - Preserve `keys:` log lines/semantics, guard, PLED behavior; no per-tick
    logs. Add `extern jiffies_msec()`.
- `src/target/g7_log.c`: forward `bt` / `hidtest` to `g7_bt_console_cmd`;
  update help lines (`"cmds: ..."`).

## Verification

1. `cd impl/g7pro-fw && make test` (all 8 host suites).
2. `scripts/g7.sh build`, `scripts/g7.sh bt-link-check`, `scripts/g7.sh emu-test`
   (normal + early-ISP; keep `tools/emu_smoke.py` log assertions intact; avoid
   log-ring flooding).
3. Commit/push.
4. Live flash only after verifying full-backup sha256
   `e158b1b4...bc16`; pair from macOS/Windows, verify HID reports over BT.

## Suggested slices (keep each turn small)

1. Preinclude + Makefile split + linker section + `sdk_glue.c` task/stack.
2. SDK adapted sources (`g7_profile_config`, `g7_edr_hid_user`, `g7_comm_edr`)
   + `g7_bt.[ch]` + `g7_bt_emu.c`; get `build`, `bt-link-check`, `emu-test`
   green.
3. `app_main.c` engine/report wiring + `g7_log.c` console commands; tests,
   build, emu, commit.
4. Live wire-up verification.

## 2026-12-20 — btstart bisect (images #3–#6), SDK flash stack blocker

- Images #3–#6 run `g7_bt_start()` only on CDC `btstart [skipmask]`, with a
  4 s HW watchdog (`wdt_init(WDT_4S)`) armed just for that call and a
  `.g7_noinit` breadcrumb ring (`btmark[]`, snapshotted/disarmed in
  `g7_guard_boot()` before any task_create) printed at next boot.
  WDT reset shows `rst_src=0x4`; power-on/pinhole `0x40`.
- SDK initcall run order in our link (index = skip bit):
  0 `sys_event_init` (early), 1 `sdfile_init` (early),
  2 `syscfg_tools_init` @0x1e144b0 (platform; loops `syscfg_ops`:
  `cfg_btif`→`syscfg_btif_init`, `cfg_vm`→`syscfg_vm_init`,
  `cfg_bin`→`syscfg_file_init`), 3 `check_otp_data`, 4 `sdk_meky_check` (late).
- Proven: `sys_event_init` + prio-7 `sys_event` task are fine.
  `sdfile_init` wedges with IRQs off (USB dies) both with and without
  `log_early_init` → the log mutex was never the root cause
  (`log_early_init` does `os_mutex_create(&log_mutex)` + 1 KiB `lbuf_init`).
  `sdfile_init` pokes SFRs 0x1E1C00/0x1E521C and calls `norflash_ioctl` /
  `_norflash_read`. Skipping it (`btstart 2`) wedges next in
  `syscfg_tools_init`.
- **Safety:** `syscfg_vm_init` contains `vm_reset`, `_vm_area_erase`,
  `_vm_defrag`, `sfc_write` and derives the VM address from sdfile partition
  info. Never run it in our boot. Verified after the `btstart 2` run (dump
  `binaries/g7pro-official/backups/verify/controller-after-btstart2.bin`):
  boot chain, VM 0xFC000, BTIF 0xFE000, key_mac 0xFF000 byte-identical to the
  stock backup; slot B == image #6.
- Mac-only UBOOT dump now verified end-to-end: CDC `boot` command →
  `4c4a:2342` on the Mac → `scripts/g7.sh vm-dump <out>` (Alpine VM USB
  passthrough works, ~680 kB/s) → controller returns to firmware by itself.
- Next: replace SDK `syscfg_ops` with g7 RAM/read-only ops (MAC from BTIF via
  read-only path, link keys in RAM), skip `sdfile_init` + `syscfg_tools_init`,
  and `--wrap` `norflash_erase`/`_norflash_write`/`sfc_write`/`sfc_erase` to
  trap+reset so the BT stack can never write flash.

## 2026-12-21 — image #7 result (RAM-only syscfg, flash writes trapped)

- Image #7 (slot sha256 `0683e33b…0681`, CRC `D8646A9D`) flashed via Pico (DONE 105/105).
- Boot healthy (`rst_src=0x2`, crash none, btmark none).
- `btstart` (default skip 0x2): sys_event_init → (sdfile_init skipped) → platform initcalls skipped →
  late initcalls 0x1e19332/0x1e1a04a OK → steps 0x2…0xa `btstack_init` (≈1.3 s) → 0xb/0x11 → 0xc done, **rc=0**.
  `syscfg reads=3 writes=1 last=0x1005d` (all RAM). No FLASH_WRITE trap; firmware stays responsive.
- **Blocker now:** `bt: ready=0 conn=0 acl=0 events=0` after >60 s; MAC `<controller-bt-addr>`, name OK;
  `blueutil --inquiry 10` from the Mac does not see the controller. The stack never delivers
  init-complete / never starts inquiry scan. Next: instrument btctrler/btstack task progress.

## 2026-12-21 — Mac-only dev loop + always-on watchdog (infrastructure)

- Images #8/#8b (Pico-flashed): app_core taskq stays empty (`os_taskq_accept` rc=22 OS_Q_EMPTY);
  `sys_event_notify` never called after btstart (sev total=0). btctrler (prio 4) and btstack
  (prio 3) tasks are created OK (live btmark ring). Static: our SYS_EVENT_HANDLER is inside
  `sys_event_handler_begin/end`. => BT stack stalls before BT_STATUS_INIT_OK.
- **Mac-only flash validated**: CDC `boot` -> UBOOT in ~2 s -> `flash.sh write-verify` (guarded to
  slot B `[0x86000,0xFC000)`; jluboottool erases exactly `[addr&~0xFFF, roundup4k(end))`) ->
  full 1 MiB read-back: boot chain/VM/BTIF/key_mac == stock, slot B == image -> controller resets
  back into firmware by itself. Wrapped as `scripts/g7.sh dev-cycle` (~70 s per cycle).
- **Watchdog always on**: `wdt_init(WDT_4S)` at end of `g7_setup_arch`; fed only by `g7_wdt_kick()`
  (app_core loop, btstart trace/initcall points). FreeRTOS `prvIdleTask` calls `wdt_clear`; it is
  wrapped to a no-op so a blocked app_core is not masked. `g7_request_isp` closes the WDT before
  UBOOT. Self-test `wdtest irq|block`: both reset (`rst_src=0x4`) and return to firmware.
- Recovery path (early boot, USB/CDC, `boot`, combo, WDT) is frozen; BT experiments only behind `btstart`.

## 2026-12-21 — BT init OK + discoverable (images #9–#12 via dev-cycle)

- #9: all tasks created (systimer, app_core, IDLE0, g7_log, sys_event, btctrler, btstack). Only 3
  inter-task posts, all btstack->btctrler (Q_USER); nothing back.
- #10: btctrler entered, `hci_controller_init` returned, consumed all msgs (os_taskq_pend 4 in / 3 out);
  **btstack task never reached its pend loop** (0/0). 9 request_irq incl. idx 27/28 (btctrler).
- #11: new CDC `tstack <task>` (TCB->pxTopOfStack, code-range words; symbolize with `llvm-nm -n`,
  RAM code physical 0x0... = alias 0x0200xxxx). btstack blocked:
  `btstack_task_init+0x220 -> restore_remote_device_info_opt -> get_last_database -> db_file_read ->
  rw_cfg_file_open -> vm_mutex_enter -> os_mutex_pend(0x5208)`; VM mutex only created by skipped
  `syscfg_vm_init`.
- Wrap reachability (link-only test): NOT redirectable (same LTO module): get_last_database,
  put_database, get_database, db_file_*, rw_cfg_file_*, vm_read, vm_mutex_enter. Redirectable:
  `restore_remote_device_info_opt`, `get_link_key`, `put_link_key`, `delete_link_key`, `os_mutex_pend/post`.
- #12: `os_mutex_pend/post` on an all-zero (never created) OS_MUTEX = counted no-op ->
  **BT_STATUS_INIT_OK, ready=1**, btstack idle in its loop, **Mac inquiry sees "GameSir G7 Pro"
  <controller-bt-addr>**. No flash write trap.
- Next: pairing. `put_database` (direct, from handle_remote_dev_type / put_link_key) -> db_file_write ->
  rw_cfg_file_write -> _vm_write -> sfc_write = FLASH_WRITE trap -> reset. Wrap get/put/delete_link_key
  into a RAM store first, then pair from the Mac.

## 2026-12-21 — Paired + working BT HID gamepad on macOS (images #13–#17)

- #13 RAM link-key store: `--wrap=get_link_key/put_link_key/delete_link_key` (signatures from lib
  disasm: get(addr r0, key_out r1, id r2) -> 1 found; put(addr, key, id); delete(addr, id)), 4 RAM
  slots in `sdk_wraps.c`. `blueutil --pair` works, reconnect hits the stored key, no FLASH_WRITE trap
  (the direct `put_database` path ends harmlessly at the uncreated VM mutex). Keys are lost on
  reset/reflash -> on the Mac `blueutil --unpair` + `--pair` after every dev-cycle.
- Mac-side diagnosis: `/usr/bin/log show --process bluetoothd --info` (zsh `log` is a builtin!),
  filter `Server.HID|Stack.L2CAP`. Local `IOHIDUserDeviceCreate` descriptor tests are impossible
  (needs an entitlement; even a minimal mouse fails).
- #14/#15/#16/#17: Mac opened ctrl (PSM 0x11) + intr (0x13) then "Creating IOHIDUserDevice ->
  Failed to create HID device". Two descriptor bugs in `g7_hid_desc_unified` (both fixed, host test
  checks collection balance): (1) mouse application collection never closed (missing `C0`);
  (2) consumer `Usage Min 0x00 / Usage Max 0x0000FFFF` (4-byte, crosses usage pages) -> now
  `2A FF 03` / `26 FF 03`. Unified descriptor is now 243 B (class desc 0xF3); report layout unchanged.
- Result: `hidutil list` shows `0x3537 0x1022 Bluetooth GameSir G7 Pro` (AppleUserHIDEventDriver),
  collections 1/5 gamepad, 1/6 keyboard, 12/1 consumer, 1/2 mouse, 1/1. `hidapi` on the Mac reads
  `hidtest 1/3/2/9` reports with correct IDs/payloads. Firmware `bt: conn=1 acl=1`.
- Lib HID internals (`__hid_ctrl_packet_handler`): every ctrl packet first goes to the user output
  callback (`hid_interrupt_callback` @0x3b98 = `g7_bt_hid_output`), then `__hid_conn_for_channel`
  (single 24 B record at `*hid`@0x3b38: +6 addr, +14 flags bit0=in-use bit1=we-initiate-intr
  bit4=accepted, +16 ctrl cid, +18 intr cid); only then `hid_ctrl_data_parse_hook`; on 0 it handles
  SET_PROTOCOL/HANDSHAKE itself. Probes: `bt` prints `out[]` (callback ring) and `ctrl[]` (hook ring).
- Open: (#18) first Mac-initiated connect after a fresh pair fails (SET_PROTOCOL 0x71 dropped, Mac
  "Failed to set protocol 2604" after 3 s); the second connect works. Controller-initiated reconnect
  (page the host on power-up) not tested yet. Pairings are RAM-only.

## 2026-12-21 — First-connect fix + controller-initiated reconnect (#18–#21)

- #18 root cause: our `g7_bt_hid_retry` (from c2-open-firmware) sent `USER_CTRL_HID_CONN` 1.5 s after
  ACL-up and `USER_CTRL_DISCONNECTION_HCI` after 3 tries. During pairing the host opens HID itself
  ~2 s after ACL-up -> both sides open PSM 0x11/0x13 at once (Mac log: `RecvConnectReq psm=17`,
  "Incoming connection refused STATUS 530"), the lib ends up with intr cid bound but ctrl cid (+16)
  = 0, so SET_PROTOCOL is dropped -> "Failed to set protocol 2604".
- #20 fix: retry holds off while the lib conn record has any cid (host is opening HID), window 5 s.
  Result: unpair -> pair -> single `--connect` works first time, 3/3 cycles, retry=0.
  (`blueutil --pair` closes its own baseband link when done — clean teardown, not a fw fault.)
- #19 safety net: `g7_bt_hid_output` (runs before the lib's channel lookup) binds the ctrl cid if it
  is 0 and the packet is not on the intr cid. Not triggered since #20 (`cid_fixups=0`).
- The lib `hid` static moves between builds (0x3b38 -> 0x3b58): never hard-code it. `g7_lib_hid_conn()`
  scans btstack `.data` for our callback pointer in `hid_interrupt_callback` (= `hid` + 0x60);
  the Makefile post-link check fails the build if that offset or the btstack_data range changes.
- #21 reconnect: `bt_connect_phone_back_start()` falls back to the RAM store's last paired host
  (`g7_lk_last_addr`) via `USER_CTRL_START_CONNEC_VIA_ADDR`. CDC `btconn`: after Mac
  `--disconnect`, reconnect within ~1 s, Mac opens HID on the incoming ACL, reports flow.
- Mac test recipe after each dev-cycle: `blueutil --unpair <controller-bt-addr>; blueutil --pair …;
  blueutil --connect …`; read input with hidapi (`uv run --with hidapi`, usage pages 1/5,1/6,12/1,1/2).
- Open: pairings are RAM-only (lost on reset) -> reconnect after power cycle needs a persistent
  link-key store (flash write path; design first). Auto-reconnect on power-up / Home press not wired.

## 2026-12-21 — Persistent pairings in the EEPROM + auto-reconnect after reset (#22)

- EEPROM inventory (two identical full read-only dumps, backup
  `binaries/g7pro-official/backups/controller-eeprom-24c64-20261221.bin`, sha256 `afc0314d…5f3d`):
  stock data at 0x0000–0x0BFF (profiles, "Profile 1"…), 0x1600–0x18FF (incl. sensor record 0x1840
  `02 6a a6`), 0x1A00–0x1BFF (looks like stock BT addresses/keys). Erased (0xFF): 0x0C00–0x15FF,
  0x1900–0x19FF, 0x1C00–0x1FFF. CDC `eedump` output is flaky on the first command of a session:
  dump in 128-byte chunks and retry each until complete.
- Store: `include/g7_lkrec.h` / `src/core/g7_lkrec.c` (host test `test_lkrec`): 4 slots × 32 B (one
  page each) at 0x1F00–0x1F7F, `'G','K',ver,id,addr[6],key[16],seq u32,CRC16-CCITT`; all-0xFF = empty.
- Driver: `g7_eeprom_write_page()` is the only write path — refuses anything outside 0x1F00–0x1FFF
  or straddling a page, bus lock shared with reads (console vs app_core), ACK polling with
  `os_time_dly(1)`, read-back verify. CDC `eewguard` self-test (PASS live).
- Flow: put/delete_link_key (btstack task) update the RAM table and mark slots dirty (full table
  evicts the oldest seq); `g7_bt_poll` (app_core) persists dirty slots at most once per second,
  retrying on error; `g7_lk_load()` runs in `btstart` before `btstack_init`. On BT init OK the
  existing path calls `bt_connect_phone_back_start()` -> pages the newest stored host.
- Result: pair+connect -> record at 0x1F00; CDC `reset`; `btstart` -> `pairings loaded: 1` -> Mac
  reconnected HID within seconds with no host action, reports flow. Full re-dump: only
  0x1F00–0x1F1F changed vs backup.
- Open: BT starts only on CDC `btstart` (experiment gate). Auto-start at boot / on Home press and
  power management are next; reconnect to a host that's off falls back to connectable (page timeout).

## 2026-12-21 — BT autostart + Home-to-reconnect (#23, #24)

- Autostart: app_core sets `g7_bt_start_req` when the guard marks the boot stable (300 scans,
  ~3 s) — early boot / USB-CDC never wait on the BT stack. Policy `g7_bt_auto_decide()` (app_core,
  uses the snapshot the frozen `g7_guard_boot` already takes): skip once if the previous boot had BT
  armed and ended in WDT reset (`rst_src=0x4`), a new crash record (`crash_count` vs
  `bt_crash_base` saved at arm), or without START_RETURN; or if `btauto 0`
  (`.g7_noinit` field `bt_auto_off`, appended at the struct end).
- First autostart image hung in `sdfile_init` (early initcall idx 1, WDT reset) — the skip-once
  policy caught it live (next boot `reason=2`, CDC up). Cause (#24, not timing: manual `btstart` at
  1.0 s uptime works): CDC `btstart` defaults to skip mask 0x2, autostart left the mask 0.
  `G7_BT_SKIP_DEFAULT` is now the initial value of `g7_bt_skip_mask`.
- Verified live: reflash without btstart -> autostart, pairing loaded from EEPROM, Mac HID
  reconnect; CDC `reset` (rst_src=0x40) -> same; `btauto 0` -> skipped (reason=1).
- Home: rising edge of logical `G7_ID_HOME` while BT started -> `g7_bt_request_reconnect()` -> poll
  pages last host if no link. Live: Mac-side disconnect, one Home press -> `btconn rc=1`, connected.
- Emu smoke test contract changed: BT starts only after guard-stable (log order check).
- Open: power management (sleep/wake, idle disconnect), LED status, real stick/trigger input
  (analog not yet wired: lx/ly/rx/ry=0), Windows/iOS host testing.
