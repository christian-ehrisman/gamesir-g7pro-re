# Controller side of the dongle: mode switch and host selection

Companion to `notes/25-custom-dongle.md` (dongle firmware, other session).
Started 2026-12-23.

## Mode switch (measured)

- The rear BT / middle / 2.4G slide switch is **not** a digital input: key2
  (PA11/PA2) and every GPIO `in` register stay unchanged across all three
  positions (CDC `keys`, `pins`).
- It is an **analog ladder on PC4 (ADC chA)**, read with CDC `trig probe`:

  | position | PC4 raw (0..1023) |
  |---|---|
  | dongle / 2.4G (end) | 0 |
  | middle (stock: wired) | ~508 |
  | Bluetooth (other end) | ~1017 |

  Steady ±1, live sweep dongle→middle→BT→dongle. PA10 (also an ADC slot)
  stays ~712 in all positions. Stock notes listed PC4 as the RGB SPI clock;
  that is only an IOMAP assignment, as the LED chain uses PC5 data alone and PC4 is
  configured as analog input by stock and by us (notes/07 updated).
- Register row: notes/16 §3.

## Host selection (implemented 2026-12-23; Mac side live-tested)

- `src/core/g7_hostsel.c` (host test `tests/test_hostsel.c`): classify with
  hysteresis, debounce, and pick the newest pairing of a role.
- Pairing records v2 (`include/g7_lkrec.h`): byte 29 = role
  (0 HOST = Mac/PC/phone, 1 DONGLE); seq is now 24 bit. v1 records (the
  existing Mac pairing) decode as HOST and are rewritten as v2 on next save.
- Role = switch side: dongle → DONGLE; middle and Bluetooth → HOST (middle
  stays BT until a wired mode exists, which is how the Mac has been used so far).
- New pairings take the current role. Reconnect (start-up, Home, `btconn`,
  tx-stall recovery) pages only the newest pairing of the current role. With
  none, the controller is discoverable + connectable, so the dongle's ~10 s
  name search ("GameSir G7 Pro") can find it.
- Moving the switch while BT is up: a link to a host of the other role is
  dropped and, 1 s later, this role's host is paged; with no link it pages
  directly.
- CDC `bthost [auto|host|dongle]`: status (switch, raw, role, slot roles/seq;
  no addresses), or pin the role in RAM (`auto` follows the switch again).

## Live test 2026-12-23

- Switch on BT: Mac reconnected by itself; its v1 record was re-saved as v2,
  role host (seq 11 -> 12).
- BT -> dongle: `role -> dongle`, `dropping link of the other role`, then
  discoverable (no dongle pairing yet). Dongle -> BT: `role -> host`,
  `btconn: rc=1`, Mac link back.
- CDC capture note: `g7_cdc.py` needs `--tickle 0.5` for a passive capture,
  otherwise it records nothing.

## Zero-key fix (2026-12-23)

- Dongle-side report: after a dongle replug the controller pages it, then
  auth fails (reason 05); the dongle still has its key.
- Suspected cause: library `handle_remote_dev_type` (g7pro.elf 0x1e1411e)
  calls `put_link_key(addr, 16 zero bytes)` for a typed (JieLi) peer when
  `get_database` has no record (always for us), and `__wrap_put_link_key`
  stored the zeros over the real key.
- Fix (`src/target/sdk_wraps.c`): all-zero keys are ignored on put (counted:
  `g7_lk_zero_puts`, shown by `bthost` and `bt`), treated as not found on get,
  and skipped when loading from EEPROM.
- Flash guard: `impl/flash-vm/flash.sh write*` now reads flash [0,0x1000) and
  refuses unless it equals the controller backup, because the dongle also
  enumerates as "BR23 UBOOT1.00".

- Live 2026-12-23: dongle `bt pair` paired in ~4 s; controller logged one
  ignored zero-key put (cause confirmed). Slots: Mac = host, dongle = dongle.
  After a dongle replug a manual `btconn` reconnected (key accepted).
- Second gap: after a link drop the controller paged at most once and then
  sat idle (the dongle never pages). Added re-paging every 8 s for 5 min
  (`G7_REPAGE_*` in g7_bt.c, notes/16 row); `bthost` shows repages/window.
  After a reboot it reconnected to the dongle by itself. Replug test: dongle
  back on USB, controller reconnected 7.7 s later with no user action, reports
  flowing (repages=1).

## Link-loss detection and reconnect timing: library facts (IR, 2026-12-23)

From btctrler.a / btstack.a bitcode (`pi32v2-clang -S -emit-llvm -x ir member.o`):
- `edr_init_cfg_t.page_timeout` / `.super_timeout` are **ms**: `btstack_hci_init`
  (btstack hci_vendor.c) passes them to `lmp_hci_write_page_timeout` /
  `lmp_hci_write_super_timeout` (fields 11/10 of `gbredr_local_dev`), **after**
  `btstack_edr_start_before_init`, so direct calls before btstack_init are
  overwritten. The btctrler converts ms*1000/625 to slots per page
  (`__page_enable`) and per link (`create_link_connection`;
  `lmp_tx_supervision_timeout` sends it to the peer when master).
- `hci_event_handler` on Encryption Change calls
  `lmp_hci_write_link_supervision_timeout(handle, page_timeout)`, but that
  function is an empty stub in btctrler: no effect.
- Per link (`struct link_connection`, list head `bredr_link_v`, a static
  symbol): field 57 `super_timeout_begin` = slot clock of the last packet
  received from the peer, refreshed in the radio rx interrupt
  (`connection_rx_handler`); field 56 = timeout in slots.
  `link_conn_super_timeout` (periodic) raises TX power (`bredr_pwr_set(lc,0,9)`)
  after > 999 slots (~625 ms) of silence, then drops the link at the timeout.
- Page scan is a scheduled radio task (`__page_scan_enable`: type 4,
  `run_slot` 32 = 20 ms window); its idle interval is not yet measured.
- The controller sends HID reports only when they change (idle: a handful
  per minute), so tx completions are not a liveness signal unless a fixed
  report rate is used.

## Replug baseline 2026-12-23 (build: LSTO 1000 ms, page 2560 ms, back-to-back re-page)

`probes/dg_replug_timing.py` (log: `probes/dg-replug-baseline-20261223.log`).
Dongle unplugged ~6.4 s, same USB port.

| step | time | clock |
|---|---|---|
| dongle port gone -> controller `link down reason=08` | 0.97 s | Mac + controller |
| dongle power-up -> `bt: connectable` | 0.46 s | dongle |
| `connectable` -> link up (status event 5) | 2.43 s | dongle |
| link up -> first report | 0.36 s | dongle |
| **plug-in -> first report** | **3.26 s** | dongle |
| power-up -> Mac set up USB / opened HID | 1.22 / 1.23 s | dongle |

User's eye (LED): disconnect 1-2 s, reconnect 2-4 s.

- The controller re-paged only once (`repages=1`), no `page ended` line: link
  up came 8.3 s after the drop, 0.3 s after the 8 s fallback re-page. The
  SDK's own immediate re-page on 0x08 was **refused** (see the next section),
  so nothing paged until the fallback: the 2.43 s wait was that, not radio
  physics.
- Floor for a replug on this Mac: USB set-up at ~1.2 s after power-up.

## Reconnect after a link loss: mechanism, fix, trace (2026-12-23)

Method: `probes/dg_reset_trials.py` resets the dongle over its CDC (`reset`;
its radio stops at once, as on an unplug; it is connectable again 0.40 s
later) and times both logs on the Mac's clock. No hands needed.

**Mechanism** (event-log build, 6 drops): `6d v=08` (connection delete,
Connection Timeout) -> the SDK handler pages at once -> `user_send_cmd_prepare`
**rc 3, refused** (the link is still being torn down; Disconnection Complete
follows ~6 ms later) -> nothing until the 8 s fallback. Not a stuck page.

**Fix** (`g7_bt.c`, `g7_comm_edr.c`; timings in notes/16):
- a lost link (0x08, LMP response timeout 0x22, instant passed 0x28) pages
  40 ms after its Disconnection Complete (`src=L`); the SDK handler no longer
  pages;
- a refused page command is retried every 100 ms (10 times); a page with no
  Connection Complete after 3.6 s is cancelled (`USER_CTRL_PAGE_CANCEL`);
  a page that ends without a link is followed by the next one 0.3 s later;
- every page goes to the newest pairing of the current role. The library's
  VM "last device" (`connect_last_device_from_vm`), which paged after a
  dongle-initiated link and ignores the role, is no longer used;
- `bt: link down reason=.. after N ms up`; CDC `btevlog` prints page counts
  (refused, cancelled, after loss) and link-event counts.

**Result**, dongle reset -> first report at the dongle (4 trials):

| | before | after |
|---|---|---|
| controller notices (LSTO 1 s) | 1.02-1.04 s | 1.02-1.05 s |
| first page after the drop | refused; next at +8.0 s | +0.04-0.05 s, rc 0 |
| first report | ~9.45 s (37 s when links kept dying) | 1.75, 1.76, 2.24, 2.71 s |

Breakdown (trial 4, after link down): page +0.05 s, Connection Complete
+0.37 s, first report ~+0.71 s. The page -> connect time (0.3-1.25 s) is the
page train search: the reset dongle has a new clock, so the controller's
clock estimate is useless. An unplug/replug is the same case.

**Trace** (`btevlog`, RAM, default on; `--wrap` of `hci_event_handler`, the
host stack's HCI event entry, and `lmp_event_handler`, the controller task's
link events; addresses and keys are not printed). A controller-paged link
to the dongle:

| after Connection Complete | event |
|---|---|
| -0.02 s | link ev 1 (connection start); remote version: JieLi (0x05d6), BT 5.4 (0x0d) |
| 0 | Connection Complete (ACL, not encrypted), max slots 5, remote name |
| +0.23 s | link ev 4 (role switch machine), **Role Change: controller now slave** |
| +0.23 s | Link Key Request; LSTO changed to 0x3200 slots (the dongle's 8 s, announced as master) |
| +0.26 s | Authentication Complete |
| +0.33 s | status 06 (connected), first report at the dongle right after |
| +0.47 s | Encryption Change: on |

- Each side times out on its **own** `super_timeout`: the controller notices
  in ~1.03 s although the announced value is 8 s; the dongle took 8 s even
  when the controller was master.
- **Links that died at once** (before the fix, `trial2.log`): 3 of 5 fresh
  links (2 dongle-paged, 1 controller-paged) were lost ~0.25 s after
  Connection Complete, before authentication, both sides at the same moment
  (controller timeout at +1.25 s, dongle at +8.2 s). That is when the dongle's
  role switch runs: hypothesis "failed role switch" (HYPOTHESES.csv), 0 of 4
  in the trace run.
- The switch is the **controller's** request (to become slave). With role
  switch turned off on the dongle the request is refused (Role Change status
  0x21, controller stays master) and the controller's library then never
  completes authentication after the Link Key Request: no HID, the link
  stalls ~10 s and drops. Reverted; role switch must stay allowed on the
  dongle. Avoiding the switch would need the controller not to ask for it;
  how is not known yet (open).
- **Where the request comes from (2026-12-26,** btctrler.a bitcode compiled
  to assembly with the vendor clang, `-x ir -S`): `lmp_master_init` sets a
  per-link flag (conn+139) when `hci_param[121]` bit 0x20 is on, which is the
  local LMP feature "role switch" (`lmp_hci_set_role_switch_supported(bool)`
  sets/clears exactly that bit); `lmp_master_stage_conn` then sends
  `lmp_master_tx_role_switch_req`. Create Connection's `allow_role_switch` is
  not it: the stack already passes 0 (measured with a `--wrap` of
  `lmp_hci_create_connection`). `config_btctler_bredr_master` = 1 (the SDK's
  "force master", used by spp_and_le) skips the same request, globally.
- **Fix (default since 2026-12-26):** pages to the receiver go out with the
  feature off (`__wrap_lmp_hci_create_connection` calls
  `lmp_hci_set_role_switch_supported(0)` in the dongle role, `(1)` in the host
  role, so links to a computer are as before). The controller stays master,
  nobody asks to switch, and the link authenticates normally. Measured with
  `g7_modecycle.py`: 43 of 43 connects, 0 drops, 0 role-switch machine events
  (before: 1 failed switch in 25), connect after Home median 3.17 s (mean
  3.02, was 3.29 median); with it as the flashed default, 10 more: 10/10,
  median 2.93 s; input reports reach the Mac and rumble from the
  Mac reaches the controller with the controller as master. Mac (host role)
  page: feature on, connected ~2 s, as before. CDC `btrs [0|1|lib]` (RAM):
  `lib` = the stack's own behaviour for comparisons.

**Both ends updated** (dongle: LSTO 1 s, no page of its own on 0x08, role
switch allowed), 6 resets: first report 1.76-2.24 s (median 2.24), detect
1.01-1.06 s, page +0.05 s every time, 6 of 6 role switches succeeded, no
early drops (`trial5`). Remaining time: ~1 s detection, 0.3-0.8 s page
train search after a reset (new dongle clock), ~0.35 s link setup.

## Open

- ~~Live test: Mac reconnect, dongle pairing, switching back and forth~~ done 2026-12-26
  (`g7_modecycle.py` 43/43 dongle connects; Mac reconnects ~2 s; HYPOTHESES #121).
- A separate BT identity (local address) per role is not needed for the
  dongle (it matches by name), but may help if macOS pages the controller while
  it is on the dongle side. Revisit if that happens.
- **Superseded by notes/24 (modes, 2026-12-26):** moves into/out of the middle restart; leaving it
  with the cable in gives "charging only" (ring dark, Home connects).
- Middle position = stock "wired" = **USB only, the radio never runs** (user decisions 2026-12-25
  and 2026-12-26):
  - BT is never started there: autostart held (`bt: switch in the middle`), and every start path
    (autostart, Home, console `btstart`) is refused at the one start site in app_main.c
    (`btstart: refused: switch in the middle`).
  - A move into the middle with BT up: clean disconnect first (`g7_bt_halt`, re-sent every 200 ms
    for up to 1.5 s, as the power-off path), role moves and pages blocked while halted, then a
    soft restart that comes back with the radio never started.
  - A move out of the middle does **not** connect by itself: `press Home to connect`; Home then
    starts BT, which pages the last host of the switch's role. Same as from power-off.
  - Unplugged in the middle: off after 1 s (`G7_PWR_OFF_WIRED`, notes/22), so a Home press there
    wakes, boots and goes straight off. Plugged in it stays on (dim steady ring).
  - Live 2026-12-26: dongle → middle on USB restarted into `bt: switch in the middle … not
    started`; unplug → off; Home → stayed off; with the switch moved back to dongle Home woke it
    and it was connected 5.3 s after the wake. (That build restarted without the clean disconnect:
    the dongle saw a supervision timeout, reason 0x08; fixed since.)
  - Still to do: USB HID gamepad output on the cable (the controller's USB is CDC only).
  - Charging in the middle: left to the charger chip (no firmware control; limit dropped by the user 2026-12-26, notes/22).
- An explicit pairing gesture (stock: unknown) for adding a second host of the
  same role.
