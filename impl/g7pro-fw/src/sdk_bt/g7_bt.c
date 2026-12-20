/* Bluetooth Classic (EDR) composite HID transport for the G7 Pro (Stage-2).
 *
 * Owns:
 *   - the local BT_CONFIG / user-cfg accessors the prebuilt SDK archives
 *     expect from apps/hid/modules/user_cfg.c (MAC from BTIF via syscfg_read,
 *     no flash writes, fallback MAC and default name);
 *   - the SDK initcall arrays (sys_event/sdfile/syscfg tools/OTP) that the
 *     stock runtime runs before the BT stack is started;
 *   - BT stack bring-up with the unified composite HID descriptor;
 *   - the SYS_BT_EVENT handler (status/HCI events + safety nets);
 *   - g7_bt_send() and the app-task poll (HID retry, tx stall watch, busy
 *     unstick, recovery reconnect), following c2-open-firmware's gp_bt.c.
 */
#include "system/includes.h"
#include "app_config.h"
#include "btcontroller_config.h"
#include "btctrler/btctrler_task.h"
#include "btstack/avctp_user.h"
#include "btstack/btstack_task.h"
#include "bt_common.h"
#include "edr_hid_user.h"
#include "app_comm_bt.h"
#include "user_cfg.h"
#include "string.h"

#include "g7_bt.h"
#include "g7_hid.h"
#include "g7_log.h"

/* SDK/stack symbols without public headers. */
extern void bt_pll_para(u32 osc, u32 sys, u8 low_power, u8 xosc);
extern void g7_sdp_set_identity(u16 vid, u16 pid, u16 version, const char *name);
extern void user_hid_regiser_wakeup_send(void *cbk);
extern int hid_diy_set_sendbuf_size(u16 size);
extern int edr_hid_data_send(u8 report_id, u8 *data, u16 len);
extern int edr_hid_is_busy(void);
extern int edr_hid_is_connected(void);
extern void edr_hid_send_unstick(void);
extern unsigned long jiffies_msec(void);
extern void vTaskSuspendAll(void);
extern long xTaskResumeAll(void);

/* Counters/errors from the HID user transport. */
extern volatile int g7_hid_send_err;
extern volatile u32 g7_hid_send_errs;

/* ---- Exported status ---------------------------------------------------- */
volatile uint32_t g7_bt_ready;
volatile uint32_t g7_bt_conn;
volatile uint32_t g7_bt_acl_up;
volatile uint32_t g7_bt_tx_busy;
volatile uint32_t g7_bt_sent;
volatile uint32_t g7_bt_errs;
volatile int32_t  g7_bt_last_err;
volatile uint32_t g7_bt_events;
volatile uint32_t g7_bt_retry;
volatile uint32_t g7_bt_drop;
volatile uint32_t g7_bt_unstick;
volatile uint32_t g7_bt_test_req;
volatile uint32_t g7_bt_step;
uint8_t g7_bt_mac[6];
char g7_bt_name[33];

/* ---- Local BT_CONFIG (replaces apps/hid/modules/user_cfg.c) -------------- */
BT_CONFIG bt_cfg = {
    .edr_name            = "GameSir G7 Pro",
    .mac_addr            = {0x02, 'G', '7', 'P', 'R', 'O'},
    .tws_local_addr      = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff},
    .rf_power            = 10,
    .dac_analog_gain     = 25,
    .mic_analog_gain     = 7,
    .tws_device_indicate = 0x6688,
};

static u8 g7_vm_mac[6] = {0};

u16 bt_get_tws_device_indicate(u8 *tws_device_indicate)
{
    (void)tws_device_indicate;
    return bt_cfg.tws_device_indicate;
}

const u8 *bt_get_mac_addr(void)
{
    return bt_cfg.mac_addr;
}

void bt_set_mac_addr(u8 *addr)
{
    memcpy(bt_cfg.mac_addr, addr, 6);
}

void bt_get_vm_mac_addr(u8 *addr)
{
    memcpy(addr, g7_vm_mac, 6);
}

void bt_get_tws_local_addr(u8 *addr)
{
    memcpy(addr, bt_cfg.tws_local_addr, 6);
}

const char *bt_get_local_name(void)
{
    return (const char *)bt_cfg.edr_name;
}

void bt_set_local_name(char *name, u8 len)
{
    if (!name) {
        return;
    }
    if (len > LOCAL_NAME_LEN - 1) {
        len = LOCAL_NAME_LEN - 1;
    }
    memcpy(bt_cfg.edr_name, name, len);
    bt_cfg.edr_name[len] = 0;
}

const char *bt_get_pin_code(void)
{
    return "0000";
}

/* ---- Stack configuration ------------------------------------------------ */
static const edr_sniff_par_t g7_sniff_param = {
    .sniff_mode = SNIFF_MODE_ANCHOR,
    .cnt_time = 1,
    .max_interval_slots = 16,
    .min_interval_slots = 16,
    .attempt_slots = 2,
    .timeout_slots = 1,
    .check_timer_period = 200,
};

static edr_init_cfg_t g7_edr_config = {
    .page_timeout = 8000,
    .super_timeout = 8000,
    .io_capabilities = 3,
    .passkey_enable = 0,
    .authentication_req = 2,
    .oob_data = 0,
    .sniff_param = &g7_sniff_param,
    .class_type = BD_CLASS_GAMEPAD,
    .report_map = g7_hid_desc_unified,
    .report_map_size = G7_HID_DESC_UNIFIED_LEN,
};

/* ---- Initcall arrays (stock runtime order) ------------------------------ */
static void g7_run_initcall_list(initcall_t *begin, initcall_t *end)
{
    for (initcall_t *p = begin; p < end; p++) {
        g7_bt_step++;
        if (*p) {
            (void)(*p)();
        }
    }
}

static void g7_run_initcalls(void)
{
    extern initcall_t early_initcall_begin[], early_initcall_end[];
    extern initcall_t platform_initcall_begin[], platform_initcall_end[];
    extern initcall_t initcall_begin[], initcall_end[];
    extern initcall_t module_initcall_begin[], module_initcall_end[];
    extern initcall_t late_initcall_begin[], late_initcall_end[];

    g7_bt_step = 0x100;
    g7_run_initcall_list(early_initcall_begin, early_initcall_end);
    g7_bt_step = 0x200;
    g7_run_initcall_list(platform_initcall_begin, platform_initcall_end);
    g7_bt_step = 0x300;
    g7_run_initcall_list(initcall_begin, initcall_end);
    g7_bt_step = 0x400;
    g7_run_initcall_list(module_initcall_begin, module_initcall_end);
    g7_bt_step = 0x500;
    g7_run_initcall_list(late_initcall_begin, late_initcall_end);
    g7_bt_step = 0x600;
}

/* ---- Send completion / in-flight tracking -------------------------------- */
static volatile u32 g7_tx_done_total;
static struct {
    volatile u32 t_send;
    volatile u8 in_flight;
} g7_tx;

static void g7_tx_done(void)
{
    if (!g7_tx.in_flight) {
        return;
    }
    g7_tx.in_flight = 0;
    g7_tx_done_total++;
}

static u32 g7_hid_errs_seen;

static void g7_mirror_hid_errs(void)
{
    u32 n = g7_hid_send_errs;
    if (n != g7_hid_errs_seen) {
        g7_bt_errs += (n - g7_hid_errs_seen);
        g7_hid_errs_seen = n;
        g7_bt_last_err = g7_hid_send_err;
    }
}

/* ---- Output reports from the host --------------------------------------- */
static void g7_bt_hid_output(u8 *packet, u16 size, u16 channel)
{
    u8 *p = packet;
    (void)channel;
    if (size >= 2 && (p[0] == 0xa2 || (p[0] & 0xf0) == 0x50)) {
        p++;
        size--;
    }
    /* Output reports (rumble/LEDs) are not handled yet. */
    (void)p;
    (void)size;
}

/* ---- Start --------------------------------------------------------------- */
static int g7_mac_valid(const u8 *mac)
{
    u8 any = 0;
    u8 allff = 1;
    for (int i = 0; i < 6; i++) {
        if (mac[i]) {
            any = 1;
        }
        if (mac[i] != 0xFF) {
            allff = 0;
        }
    }
    return any && !allff;
}

int g7_bt_start(void)
{
    const char *name = "GameSir G7 Pro";
    u8 mac[6];
    int ret;

    g7_bt_step = 1;
    g7_run_initcalls();

    g7_bt_step = 2;
    ret = syscfg_read(CFG_BT_MAC_ADDR, mac, sizeof(mac));
    g7_bt_step = 3;
    if (ret != (int)sizeof(mac) || !g7_mac_valid(mac)) {
        static const u8 fallback[6] = {0x02, 'G', '7', 'P', 'R', 'O'};
        memcpy(mac, fallback, 6);
    }
    bt_set_mac_addr(mac);
    memcpy(g7_bt_mac, mac, 6);

    int nlen = (int)strlen(name);
    if (nlen > 32) {
        nlen = 32;
    }
    memcpy(g7_bt_name, name, (size_t)nlen);
    g7_bt_name[nlen] = 0;

    g7_bt_step = 4;
    /* Boot clock is already BT_NORMAL_HZ (24 MHz) before tick_timer_init();
     * only switch if it differs, since a runtime clk_set would re-clock the
     * already-programmed FreeRTOS tick timer and USB PLL domain. */
    if ((u32)clk_get("sys") != (u32)BT_NORMAL_HZ) {
        (void)clk_set("sys", BT_NORMAL_HZ);
    }
    u32 sys_clk = (u32)clk_get("sys");
    g7_bt_step = 5;
    bt_pll_para(TCFG_CLOCK_OSC_HZ, sys_clk, 0, 0);
    g7_bt_step = 6;

    g7_sdp_set_identity(0x3537, 0x1022, 0x0255, name);
    g7_bt_step = 7;
    btstack_edr_start_before_init(&g7_edr_config, 0);
    g7_bt_step = 8;
    user_hid_init(g7_bt_hid_output);
    g7_bt_step = 9;
    bt_set_local_name((char *)name, (u8)nlen);
    g7_bt_step = 10;
    btstack_init();
    g7_bt_step = 11;

    user_hid_regiser_wakeup_send(g7_tx_done);
    if (!hid_diy_set_sendbuf_size(2 + 80)) {
        g7_bt_last_err = -1;
        g7_bt_step = 0xdead;
        return -1;
    }
    g7_bt_step = 12;
    return 0;
}

/* ---- Sending ------------------------------------------------------------- */
int g7_bt_send(uint8_t rid, const uint8_t *payload, uint16_t len)
{
    if (!edr_hid_is_connected()) {
        g7_bt_conn = 0;
        g7_bt_last_err = 1;
        g7_bt_errs++;
        return 1;
    }
    if (len > 80u) {
        g7_bt_last_err = 2;
        g7_bt_errs++;
        return 2;
    }
    if (edr_hid_is_busy()) {
        g7_bt_tx_busy = 1;
        g7_bt_last_err = 4;
        g7_bt_errs++;
        return 4;
    }

    g7_tx.t_send = (u32)jiffies_msec();
    g7_tx.in_flight = 1;
    u32 errs_before = g7_hid_send_errs;
    vTaskSuspendAll();
    int r = edr_hid_data_send(rid, (u8 *)payload, len);
    xTaskResumeAll();
    g7_mirror_hid_errs();

    if (r) {
        g7_tx.in_flight = 0;
        g7_bt_last_err = r;
        if (g7_hid_send_errs == errs_before) {
            g7_bt_errs++;
        }
        if (r == 1) {
            g7_bt_conn = 0;
        }
        return r;
    }
    if (g7_hid_send_errs != errs_before) {
        /* user_send_cmd_prepare refused the HID send inside the transport;
         * surface it as busy so the app keeps the report dirty and retries. */
        g7_tx.in_flight = 0;
        g7_bt_tx_busy = edr_hid_is_busy() ? 1u : 0u;
        return 4;
    }
    g7_bt_sent++;
    return 0;
}

int g7_bt_connected(void)
{
    return edr_hid_is_connected() != 0;
}

int g7_bt_busy(void)
{
    return edr_hid_is_busy() != 0;
}

/* ---- Poll: safety nets --------------------------------------------------- */
#define G7_HID_RETRY_MS   1500u
#define G7_HID_RETRIES    3u
#define G7_TX_STALL_MS    20000u
#define G7_TX_RUNUP_MS    1000u
#define G7_UNSTICK_MS     250u
#define G7_RECONNECT_MS   1000u

static u8 g7_recover_reconnect;

static void g7_bt_hid_retry(u8 connected, uint32_t now_ms)
{
    static uint32_t t0;
    static u8 waiting, tries;
    if (connected || !g7_bt_acl_up) {
        waiting = 0;
        tries = 0;
        return;
    }
    if (!waiting) {
        waiting = 1;
        t0 = now_ms;
    }
    if ((uint32_t)(now_ms - t0) < G7_HID_RETRY_MS) {
        return;
    }
    t0 = now_ms;
    if (tries < G7_HID_RETRIES) {
        tries++;
        g7_bt_retry++;
        user_send_cmd_prepare(USER_CTRL_HID_CONN, 0, NULL);
    } else {
        tries = 0;
        g7_bt_drop++;
        user_send_cmd_prepare(USER_CTRL_DISCONNECTION_HCI, 0, NULL);
    }
}

static void g7_bt_tx_watch(u8 connected, uint32_t now_ms)
{
    static uint32_t done_seen, sent_seen, since_ms;
    static uint32_t down_ms;
    static uint32_t said_ms;

    if (!connected || g7_tx_done_total != done_seen || g7_bt_sent == sent_seen) {
        done_seen = g7_tx_done_total;
        sent_seen = g7_bt_sent;
        since_ms = now_ms;
    } else if ((int32_t)(now_ms - since_ms) > (int32_t)G7_TX_STALL_MS &&
               (g7_bt_sent - sent_seen) > 50u) {
        user_send_cmd_prepare(USER_CTRL_DISCONNECTION_HCI, 0, NULL);
        g7_recover_reconnect = 1;
        g7_bt_drop++;
        sent_seen = g7_bt_sent;
        since_ms = now_ms + 10000u;
    } else if ((int32_t)(now_ms - since_ms) > (int32_t)G7_TX_RUNUP_MS &&
               (g7_bt_sent - sent_seen) > 50u) {
        if ((uint32_t)(now_ms - said_ms) > 1000u) {
            said_ms = now_ms;
            g7_log("bt: tx run-up %ums sent=%u errs=%u",
                   (unsigned)(now_ms - since_ms),
                   (unsigned)(g7_bt_sent - sent_seen),
                   (unsigned)g7_bt_errs);
        }
    }

    if (g7_recover_reconnect && !g7_bt_acl_up && !connected) {
        if (!down_ms) {
            down_ms = now_ms;
        } else if ((uint32_t)(now_ms - down_ms) > G7_RECONNECT_MS) {
            g7_recover_reconnect = 0;
            down_ms = 0;
            bt_connect_phone_back_start();
        }
    } else if (connected || g7_bt_acl_up) {
        down_ms = 0;
    }

    if (connected && g7_tx.in_flight && edr_hid_is_busy() &&
        (int32_t)(now_ms - g7_tx.t_send) > (int32_t)G7_UNSTICK_MS) {
        g7_tx.in_flight = 0;
        edr_hid_send_unstick();
        g7_bt_unstick++;
    }
}

void g7_bt_poll(uint32_t now_ms)
{
    u8 connected = edr_hid_is_connected() ? 1u : 0u;
    g7_bt_conn = connected;
    g7_bt_tx_busy = edr_hid_is_busy() ? 1u : 0u;
    g7_mirror_hid_errs();

    g7_bt_hid_retry(connected, now_ms);
    g7_bt_tx_watch(connected, now_ms);
}

/* ---- Stack events -------------------------------------------------------- */
static void g7_bt_event_handler(struct sys_event *e)
{
    if (e->type != SYS_BT_EVENT) {
        return;
    }
    g7_bt_events++;
    bt_comm_edr_sniff_clean();

    if ((u32)e->arg == SYS_BT_EVENT_TYPE_CON_STATUS) {
        struct bt_event *bt = &e->u.bt;
        if (bt->event == BT_STATUS_INIT_OK) {
            g7_log("bt: init ok");
            btstack_edr_start_after_init(0);
            if (!bt_connect_phone_back_start()) {
                bt_wait_phone_connect_control(1);
            }
            g7_bt_ready = 1;
        } else {
            bt_comm_edr_status_event_handler(bt);
        }
    } else if ((u32)e->arg == SYS_BT_EVENT_TYPE_HCI_STATUS) {
        struct bt_event *bt = &e->u.bt;
        if (bt->event == HCI_EVENT_CONNECTION_COMPLETE) {
            g7_bt_acl_up = (bt->value == ERROR_CODE_SUCCESS) ? 1u : 0u;
        } else if (bt->event == HCI_EVENT_DISCONNECTION_COMPLETE) {
            g7_bt_acl_up = 0;
        }
        bt_comm_edr_hci_event_handler(bt);
    }
}

SYS_EVENT_HANDLER(SYS_BT_EVENT, g7_bt_event_handler, 4);

/* ---- Console commands ---------------------------------------------------- */
void g7_bt_console_cmd(const char *cmd)
{
    if (!cmd) {
        return;
    }
    if (strncmp(cmd, "hidtest", 7) == 0) {
        const char *p = cmd + 7;
        while (*p == ' ') {
            p++;
        }
        unsigned rid = 0;
        while (*p >= '0' && *p <= '9') {
            rid = rid * 10u + (unsigned)(*p - '0');
            p++;
        }
        if (rid == 0u || rid > 255u) {
            g7_log("bt: usage: hidtest <rid>");
            return;
        }
        g7_bt_test_req = rid;
        g7_log("bt: test rid=%u", rid);
        return;
    }
    if (strncmp(cmd, "bt", 2) == 0 && (cmd[2] == 0 || cmd[2] == ' ')) {
        g7_bt_conn = edr_hid_is_connected() ? 1u : 0u;
        g7_bt_tx_busy = edr_hid_is_busy() ? 1u : 0u;
        g7_mirror_hid_errs();
        g7_log("bt: ready=%u conn=%u acl=%u busy=%u",
               (unsigned)g7_bt_ready, (unsigned)g7_bt_conn,
               (unsigned)g7_bt_acl_up, (unsigned)g7_bt_tx_busy);
        g7_log("bt: sent=%u errs=%u last=%d events=%u",
               (unsigned)g7_bt_sent, (unsigned)g7_bt_errs,
               (int)g7_bt_last_err, (unsigned)g7_bt_events);
        g7_log("bt: retry=%u drop=%u unstick=%u step=0x%x",
               (unsigned)g7_bt_retry, (unsigned)g7_bt_drop,
               (unsigned)g7_bt_unstick, (unsigned)g7_bt_step);
        g7_log("bt: mac=%02x:%02x:%02x:%02x:%02x:%02x name=%s",
               g7_bt_mac[0], g7_bt_mac[1], g7_bt_mac[2], g7_bt_mac[3],
               g7_bt_mac[4], g7_bt_mac[5], g7_bt_name);
        return;
    }
    g7_log("bt: cmds: bt | hidtest <rid>");
}
