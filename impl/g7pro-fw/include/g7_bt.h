#ifndef G7_BT_H
#define G7_BT_H

#include <stdint.h>
#include <stddef.h>

/* Stage-2 Bluetooth Classic (EDR) composite HID transport.
 *
 * This header is deliberately stdint-only: it is included both by the
 * target C units (no SDK headers) and by the SDK-side g7_bt.c.  The
 * SDK-dependent implementation lives in src/sdk_bt/g7_bt.c; the emulator
 * build links src/target/g7_bt_emu.c with the same API instead. */

/* Status / diagnostics exported for the console and tests. */
extern volatile uint32_t g7_bt_ready;     /* BT stack initialised (INIT_OK) */
extern volatile uint32_t g7_bt_conn;      /* HID interrupt channel connected */
extern volatile uint32_t g7_bt_acl_up;    /* ACL link up (HCI events) */
extern volatile uint32_t g7_bt_tx_busy;   /* SDK send-busy flag */
extern volatile uint32_t g7_bt_sent;      /* reports queued successfully */
extern volatile uint32_t g7_bt_errs;      /* failed send attempts */
extern volatile int32_t  g7_bt_last_err;  /* last nonzero send error */
extern volatile uint32_t g7_bt_events;    /* SYS_BT_EVENT count */
extern volatile uint32_t g7_bt_retry;     /* ACL-without-HID retries sent */
extern volatile uint32_t g7_bt_drop;      /* links dropped by safety nets */
extern volatile uint32_t g7_bt_unstick;   /* busy flags cleared */
extern volatile uint32_t g7_bt_test_req;  /* `hidtest <rid>` request (0: none) */
extern volatile uint32_t g7_bt_step;      /* bring-up progress marker */
extern volatile uint32_t g7_bt_start_req; /* `btstart` console request */
/* Bisect: bit N skips the Nth SDK initcall in run order (0 sys_event_init,
 * 1 sdfile_init, 2 platform, 3 check_otp_data, 4 sdk_meky_check). */
/* Initcall skip mask for g7_bt_start(): bit n skips early initcall n.
 * Default skips sdfile_init (idx 1), which never returns on this target
 * (bisect #24: autostart without the mask hung there, WDT reset). */
#define G7_BT_SKIP_DEFAULT 0x2u
extern volatile uint32_t g7_bt_skip_mask;
extern volatile uint32_t g7_bt_started;   /* g7_bt_start() returned */
extern uint8_t g7_bt_mac[6];
extern char g7_bt_name[33];

/* Run the SDK initcall arrays, set up the BT stack identity/HID descriptor
 * and start the Bluetooth Classic stack.  Returns 0 on success, -1 if the
 * SDK refused the HID send-buffer size. */
int g7_bt_start(void);

/* Periodic safety nets: HID channel retry, tx stall watch, busy unstick and
 * recovery reconnect.  Call from the app task loop with a millisecond clock. */
void g7_bt_poll(uint32_t now_ms);

/* Queue one input report: report ID `rid` followed by `len` payload bytes
 * (rid byte excluded).  Returns 0 queued, 1 not connected, 2 payload > 80,
 * 3 queue full, 4 SDK send-busy. */
int g7_bt_send(uint8_t rid, const uint8_t *payload, uint16_t len);

int g7_bt_connected(void);
/* Ask the BT poll to page the most recently paired host (Home press,
 * `btconn`); ignored while a link is up. */
void g7_bt_request_reconnect(void);
int g7_bt_busy(void);

/* Mode switch moved to `pos` (G7_SW_*, g7_hostsel.h): pick the pairing
 * role it selects and, once BT is up, drop a link of the other role and page
 * the newest host of this role (or become discoverable when there is none).
 * Called from app_core; safe before BT start. */
void g7_bt_switch_changed(unsigned pos);

/* Power-off (g7_power): drop the link, stop every page and keep inquiry/
 * page scan off for good (the SDK re-enables them on Disconnection Complete,
 * and a host pages straight back).  Safe before BT start. */
void g7_bt_halt(void);
extern volatile uint32_t g7_bt_halted;
/* An ACL or HID link is still up. */
int g7_bt_link_up(void);
/* BT up, no link, and no saved host for the switch's role: discoverable,
 * waiting to be paired (LED fast blink). */
int g7_bt_pairing(void);

/* Console handler for `bt` status and `hidtest <rid>` (output via g7_log). */
void g7_bt_console_cmd(const char *cmd);

#endif /* G7_BT_H */
