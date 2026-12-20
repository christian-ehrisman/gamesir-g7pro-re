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
