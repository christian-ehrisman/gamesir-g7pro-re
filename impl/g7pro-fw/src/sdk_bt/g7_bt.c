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
#include "g7_boot.h"
#include "string.h"

#include "g7_bt.h"
#include "g7_rumble_target.h"
#include "g7_hid.h"
#include "g7_log.h"
#include "g7_hostsel.h"
#include "g7_lkrec.h"
#include "g7_lq.h"
#include "g7_ble.h"
#include "g7_board.h"

/* Link quality (CDC `lq`, notes/28); the scan side runs in app_main. */
extern g7_lq_t g7_lq;
extern s8 bredr_get_rssi_for_address(u8 *address);

/* SDK/stack symbols without public headers. */
extern void log_early_init(int buf_size);
extern void os_time_dly(int ticks);
extern void bt_pll_para(u32 osc, u32 sys, u8 low_power, u8 xosc);
extern void g7_sdp_set_identity(u16 vid_source, u16 vid, u16 pid, u16 version,
                                const char *name);

/* Bluetooth identity (Device ID record) for the next BT start.  CDC
 * `bt id <tag>`, kept in .g7_noinit (app_main.c): survives soft/WDT resets,
 * power-off returns to 0 = GameSir.  Test of macOS GameController profiles
 * (notes/29): macOS matches its controller database on VID/PID (+ version
 * for some entries) and maps buttons by HID usage, read from
 * GameControllers-Custom.bundle on the Mac.  The device name stays ours. */
struct g7_bt_ident {
    const char *tag;
    u16 src, vid, pid, ver;
    u8 xb;  /* 1: g7_hid_desc_bt_xb + g7_hid_gamepad_report_xb toward BT hosts */
};
static const struct g7_bt_ident g7_bt_idents[] = {
    {"gamesir", 2u, 0x3537u, 0x1022u, 0x0255u, 0u},  /* stock G7 Pro (USB-IF VID) */
    {"vizier",  1u, 0x0111u, 0x1444u, 0x0100u, 1u},  /* com.SteelSeries.Vizier.White.Bluetooth (BT SIG VID) */
    {"3e",      2u, 0x2DC8u, 0x202Fu, 0x0100u, 0u},  /* com.8BitDo.Ultimate3E.Bluetooth, needs version 256 */
};
/* Layout the SDP record advertised at this BT start (a later `bt id` only
 * takes effect at the next start).  The receiver dongle parses the G7
 * layout whatever the SDP says, so the Vizier layout goes to hosts only. */
static u8 g7_bt_xb_started;
extern uint8_t g7_lk_get_role(void);
int g7_bt_report_xb(void)
{
    return g7_bt_xb_started && g7_lk_get_role() == G7_LKREC_ROLE_HOST;
}
#define G7_BT_IDENT_N (sizeof(g7_bt_idents) / sizeof(g7_bt_idents[0]))
extern unsigned g7_bt_id_get(void);
extern void g7_bt_id_set(unsigned id);

static const struct g7_bt_ident *g7_bt_ident(void)
{
    unsigned id = g7_bt_id_get();
    return &g7_bt_idents[id < G7_BT_IDENT_N ? id : 0u];
}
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
    /* Both ms.  btstack_hci_init (btstack.a hci_vendor.c) passes them to
     * lmp_hci_write_page_timeout / lmp_hci_write_super_timeout; the btctrler
     * converts ms*1000/625 to slots for each page (__page_enable) and each
     * link (create_link_connection, LMP_supervision_timeout from the master).
     * Were 8000/8000: a lost link was noticed after 8 s and each page ran 8 s.
     * Register: notes/16 §3, notes/21. */
    .page_timeout = 2560,   /* covers both page trains vs a 1.28 s scan */
    .super_timeout = 1000,  /* notice a lost link within ~1 s */
    .io_capabilities = 3,
    .passkey_enable = 0,
    .authentication_req = 2,
    .oob_data = 0,
    .sniff_param = &g7_sniff_param,
    .class_type = BD_CLASS_GAMEPAD,
#ifdef G7_BT_DESC_STOCK_GAMEPAD
    /* Bisect #16: stock 78-byte gamepad descriptor only. */
    .report_map = g7_hid_desc_gamepad,
    .report_map_size = G7_HID_DESC_GAMEPAD_LEN,
#else
    /* Unified descriptor behind an empty GamePad collection (macOS primary
     * usage for SDL/Moonlight, include/g7_hid.h). */
    .report_map = g7_hid_desc_bt,
    .report_map_size = G7_HID_DESC_BT_LEN,
#endif
};

/* Diagnostic breadcrumb that reaches the CDC ring before the next SDK call
 * can disable IRQs or wedge the task.  os_time_dly(1) lets the prio-5 log
 * task flush the queued line (app_core runs at prio 1). */
static void g7_bt_trace(uint32_t step, const char *what)
{
    g7_bt_step = step;
    g7_btmark(G7_BTMARK_STEP, step);
    g7_wdt_kick();
    g7_log("btstep: 0x%x %s", (unsigned)step, what);
    os_time_dly(1);
}

/* ---- Initcall arrays (stock runtime order) ------------------------------ */
volatile uint32_t g7_bt_skip_mask = G7_BT_SKIP_DEFAULT;
static uint32_t g7_initcall_idx;

static void g7_run_initcall_list(initcall_t *begin, initcall_t *end)
{
    for (initcall_t *p = begin; p < end; p++) {
        uint32_t idx = g7_initcall_idx++;
        g7_bt_step++;
        if (idx < 32u && (g7_bt_skip_mask & (1u << idx))) {
            g7_log("btinit: 0x%x fn=%08x SKIPPED (idx %u)",
                   (unsigned)g7_bt_step, (unsigned)(uintptr_t)*p,
                   (unsigned)idx);
            continue;
        }
        g7_log("btinit: 0x%x fn=%08x", (unsigned)g7_bt_step,
               (unsigned)(uintptr_t)*p);
        os_time_dly(1);
        g7_wdt_kick();
        g7_btmark(G7_BTMARK_INITCALL_PRE, (uint32_t)(uintptr_t)*p);
        if (*p) {
            (void)(*p)();
        }
        g7_btmark(G7_BTMARK_INITCALL_POST, (uint32_t)(uintptr_t)*p);
        g7_log("btinit: 0x%x done", (unsigned)g7_bt_step);
    }
}

static void g7_run_initcalls(void)
{
    extern initcall_t early_initcall_begin[], early_initcall_end[];
    extern initcall_t platform_initcall_begin[], platform_initcall_end[];
    extern initcall_t initcall_begin[], initcall_end[];
    extern initcall_t module_initcall_begin[], module_initcall_end[];
    extern initcall_t late_initcall_begin[], late_initcall_end[];

    g7_initcall_idx = 0u;
    g7_bt_trace(0x100, "early_initcalls");
    g7_run_initcall_list(early_initcall_begin, early_initcall_end);
    g7_bt_trace(0x200, "platform_initcalls");
    /* SAFETY: platform initcalls (syscfg_tools_init: syscfg_btif_init,
     * syscfg_vm_init with VM erase/defrag/write paths, syscfg_file_init)
     * are never run; syscfg_read/write are RAM-only wrappers instead. */
    g7_initcall_idx += (uint32_t)(platform_initcall_end - platform_initcall_begin);
    g7_log("btinit: platform initcalls skipped (n=%u, syscfg RAM-only)",
           (unsigned)(platform_initcall_end - platform_initcall_begin));
    g7_bt_trace(0x300, "initcalls");
    g7_run_initcall_list(initcall_begin, initcall_end);
    g7_bt_trace(0x400, "module_initcalls");
    g7_run_initcall_list(module_initcall_begin, module_initcall_end);
    g7_bt_trace(0x500, "late_initcalls");
    g7_run_initcall_list(late_initcall_begin, late_initcall_end);
    g7_bt_trace(0x600, "initcalls_done");
}

/* ---- Poll-interval request (LMP QoS) ------------------------------------- */
/* JieLi controller vendor hook (btctrler.a lmp.c): when non-zero, the LMP
 * layer sends LMP_quality_of_service_req(poll interval, N_BC 2) to the
 * master during link setup (after the master's max_slot_req).  macOS polls a
 * slave only every ~30 ms otherwise, so 100 Hz reports arrive in clumps of
 * ~3 (measured 2026-12-23, notes/19). */
extern void lmp_vendor_qos_interval_config(u16 p_interval);

/* Default 8 slots (5 ms): proved 2026-12-23 with a PacketLogger HCI trace -
 * without it the Mac polls ~every 35 ms and 100 Hz reports arrive in clumps
 * of ~3; with it they arrive every 10 ms (notes/19, notes/16). */
#define G7_BT_QOS_DEFAULT_SLOTS 8u
static u16 g7_qos_slots = G7_BT_QOS_DEFAULT_SLOTS;

void g7_bt_qos_set(unsigned slots)
{
    if (slots != 0u && (slots < 6u || slots > 4096u)) {
        return;
    }
    g7_qos_slots = (u16)slots;
    lmp_vendor_qos_interval_config(g7_qos_slots);
}

unsigned g7_bt_qos_get(void)
{
    return g7_qos_slots;
}

/* ---- Send completion / in-flight tracking -------------------------------- */
static volatile u32 g7_tx_done_total;
static struct {
    volatile u32 t_send;
    volatile u8 in_flight;
} g7_tx;

/* send -> send-done latency histogram (ms): <3 <6 <12 <25 <50 >=50, and
 * send-to-send gaps, for report pacing (notes/19, 2026-12-23) */
volatile u32 g7_tx_lat_hist[6], g7_tx_lat_max, g7_tx_gap_hist[6];
static u32 g7_tx_prev_send;

static unsigned g7_lat_bin(u32 d)
{
    return d < 3u ? 0u : d < 6u ? 1u : d < 12u ? 2u : d < 25u ? 3u : d < 50u ? 4u : 5u;
}

static void g7_tx_done(void)
{
    if (!g7_tx.in_flight) {
        return;
    }
    g7_tx.in_flight = 0;
    g7_tx_done_total++;
    g7_lq_done(&g7_lq, (u32)jiffies_msec());
    u32 d = (u32)jiffies_msec() - g7_tx.t_send;
    g7_tx_lat_hist[g7_lat_bin(d)]++;
    if (d > g7_tx_lat_max) {
        g7_tx_lat_max = d;
    }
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
/* Bisect #14 probe: every packet the lib hands the user output callback
 * (control + interrupt): {b0..b3, size|channel<<16}. */
/* The lib's static `hid` (pointer to its single 24-byte HID conn record:
 * +6 addr, +14 flags, +16 ctrl cid, +18 intr cid) is not linkable.  Its
 * neighbour `hid_interrupt_callback` sits at +0x60 in the same lib .data
 * block (fixed in the shipped lib; checked post-link in the Makefile) and
 * holds our g7_bt_hid_output after user_hid_init().  Find it by scanning
 * btstack .data once. */
#if G7_BLE
#define G7_LIB_HID_CB_OFF 0x74u   /* LE host stack linked: LTO merges btstack .data differently */
#else
#define G7_LIB_HID_CB_OFF 0x60u
#endif
extern u8 btstack_data_start[], btstack_data_end[];
static void g7_bt_hid_output(u8 *packet, u16 size, u16 channel);
static u8 *const *g7_lib_hid_pp;

static u8 *g7_lib_hid_conn(void)
{
    if (!g7_lib_hid_pp) {
        u32 *p = (u32 *)(((uintptr_t)btstack_data_start + G7_LIB_HID_CB_OFF + 3u) & ~(uintptr_t)3u);
        u32 *e = (u32 *)btstack_data_end;
        for (; p < e; p++) {
            if (*p == (u32)(uintptr_t)g7_bt_hid_output) {
                g7_lib_hid_pp = (u8 *const *)((u8 *)p - G7_LIB_HID_CB_OFF);
                break;
            }
        }
        if (!g7_lib_hid_pp) {
            return 0;
        }
    }
    u8 *c = *g7_lib_hid_pp;
    if ((u32)(uintptr_t)c < 0x1000u || (u32)(uintptr_t)c >= 0x220000u) {
        return 0;
    }
    return c;
}
volatile u8 g7_conn_snap[4][24];
volatile u32 g7_ctrl_cid_fixups;
volatile u32 g7_out_n;
volatile u32 g7_out_ring[8][2];

static void g7_bt_hid_output(u8 *packet, u16 size, u16 channel)
{
    u8 *p = packet;
    {
        u32 w = 0;
        for (int i = 0; i < 4 && i < size; i++) {
            w |= (u32)packet[i] << (8 * i);
        }
        u32 k = g7_out_n++ & 7u;
        g7_out_ring[k][0] = w;
        g7_out_ring[k][1] = (u32)size | ((u32)channel << 16);
        /* Bisect #18 probe: snapshot the lib's single HID conn record
         * (see g7_lib_hid_conn) as seen when this packet arrived. */
        u8 *c = g7_lib_hid_conn();
        if (c) {
            if (k < 4) {
                for (int i = 0; i < 24; i++) {
                    g7_conn_snap[k][i] = c[i];
                }
            }
            /* #18 fix: when the host opens HID during pairing, the lib's
             * record gets the interrupt cid (+18) but its control cid (+16)
             * stays 0, so __hid_conn_for_channel() fails and SET_PROTOCOL is
             * dropped (macOS: "Failed to set protocol 2604", disconnect).
             * This callback runs before that lookup: bind the cid here. */
            u16 ctl = (u16)(c[16] | (c[17] << 8));
            u16 itr = (u16)(c[18] | (c[19] << 8));
            if ((c[14] & 1u) && ctl == 0 && channel != 0 && channel != itr) {
                c[16] = (u8)channel;
                c[17] = (u8)(channel >> 8);
                g7_ctrl_cid_fixups++;
            }
        }
    }
    if (size >= 2 && (p[0] == 0xa2 || (p[0] & 0xf0) == 0x50)) {
        p++;
        size--;
    }
    /* Output report 3: rumble (>= 5 B payload) or keyboard LEDs (1 B);
     * g7_rumble_parse() tells them apart by length. */
    if (size >= 2 && p[0] == 3) {
        g7_rumble_post(p + 1, (unsigned)(size - 1));
    }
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

    g7_bt_trace(1, "log_early_init");
    /* SDK initcalls (sdfile_init) call printf/put_buf, which take the SDK
     * log mutex via log_output_lock -> os_mutex_pend.  Without this the
     * mutex is zeroed .bss and the app task blocks forever at step 0x102. */
    log_early_init(1024);
    g7_bt_trace(0x101, "log_early_init_done");
    g7_run_initcalls();

    g7_bt_trace(2, "syscfg_read");
    ret = syscfg_read(CFG_BT_MAC_ADDR, mac, sizeof(mac));
    g7_bt_trace(3, "mac name prep");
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

    g7_bt_trace(4, "clk_get sys");
    /* Boot clock is already G7_SYS_HZ (48 MHz) before tick_timer_init();
     * only switch if it differs, since a runtime clk_set would re-clock the
     * already-programmed FreeRTOS tick timer and USB PLL domain.  (The SDK
     * demo board's BT_NORMAL_HZ is 24 MHz; the keyboard board's is 48.) */
    if ((u32)clk_get("sys") != (u32)G7_SYS_HZ) {
        (void)clk_set("sys", G7_SYS_HZ);
    }
    u32 sys_clk = (u32)clk_get("sys");
    g7_bt_trace(5, "bt_pll_para");
    bt_pll_para(TCFG_CLOCK_OSC_HZ, sys_clk, 0, 0);
    g7_bt_trace(6, "sdp_identity");
    {
        const struct g7_bt_ident *id = g7_bt_ident();
        g7_sdp_set_identity(id->src, id->vid, id->pid, id->ver, name);
        g7_bt_xb_started = id->xb;
#ifndef G7_BT_DESC_STOCK_GAMEPAD
        g7_edr_config.report_map = id->xb ? g7_hid_desc_bt_xb : g7_hid_desc_bt;
        g7_edr_config.report_map_size = id->xb ? G7_HID_DESC_BT_XB_LEN : G7_HID_DESC_BT_LEN;
#endif
        g7_log("btstart: id %s %04x:%04x v%04x src %u desc %u B", id->tag, (unsigned)id->vid,
               (unsigned)id->pid, (unsigned)id->ver, (unsigned)id->src,
               (unsigned)g7_edr_config.report_map_size);
    }
    g7_bt_trace(7, "btstack_edr_start_before_init");
    btstack_edr_start_before_init(&g7_edr_config, 0);
    lmp_vendor_qos_interval_config(g7_qos_slots);   /* ask the Mac for a 5 ms poll */
    g7_bt_trace(8, "user_hid_init");
    user_hid_init(g7_bt_hid_output);
    g7_bt_trace(9, "bt_set_local_name");
    bt_set_local_name((char *)name, (u8)nlen);
    {
        extern int g7_lk_load(void);
        g7_log("btstart: pairings loaded from EEPROM: %d", g7_lk_load());
    }
#if G7_BLE
    g7_bt_trace(0x12, "ble_before_btstack_init");
    g7_ble_before_btstack_init();
#endif
    g7_bt_trace(10, "btstack_init");
    btstack_init();
    g7_bt_trace(11, "user_hid_regiser_wakeup_send");

    user_hid_regiser_wakeup_send(g7_tx_done);
    g7_bt_trace(0x11, "hid_diy_set_sendbuf_size");
    if (!hid_diy_set_sendbuf_size(2 + 80)) {
        g7_bt_last_err = -1;
        g7_bt_step = 0xdead;
        return -1;
    }
    g7_bt_trace(12, "g7_bt_start_done");
    return 0;
}

/* ---- Sending ------------------------------------------------------------- */
u32 g7_bt_send_ms, g7_bt_send_n;   /* time inside edr_hid_data_send (CDC `ble`) */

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
    if (g7_tx_prev_send) {
        g7_tx_gap_hist[g7_lat_bin(g7_tx.t_send - g7_tx_prev_send)]++;
    }
    g7_tx_prev_send = g7_tx.t_send;
    u32 errs_before = g7_hid_send_errs;
    vTaskSuspendAll();
    u32 send_t0 = (u32)jiffies_msec();
    int r = edr_hid_data_send(rid, (u8 *)payload, len);
    g7_bt_send_ms += (u32)jiffies_msec() - send_t0;
    g7_bt_send_n++;
    if (r == 0 && g7_hid_send_errs == errs_before) {
        g7_lq_sent(&g7_lq, g7_tx.t_send);   /* before the stack can report it done */
    }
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
#define G7_HID_RETRY_MS   5000u
#define G7_HID_RETRIES    3u
#define G7_TX_STALL_MS    20000u
#define G7_TX_RUNUP_MS    1000u
#define G7_UNSTICK_MS     250u
#define G7_RECONNECT_MS   1000u

static u8 g7_recover_reconnect;
static volatile u8 g7_bt_conn_req;

void g7_bt_request_reconnect(void)
{
    g7_bt_conn_req = 1;
}

/* ---- Host selection by mode switch (notes/21) -----------------------------
 * The switch picks the pairing role; `bthost host|dongle` pins it (RAM only,
 * `bthost auto` follows the switch again). */
extern void g7_lk_set_role(uint8_t role);
extern uint8_t g7_lk_get_role(void);
extern int g7_lk_role_of(const uint8_t addr[6]);
extern int g7_lk_slot_info(uint32_t i, uint8_t *used, uint8_t *role, uint32_t *seq);
extern void bt_comm_edr_get_remote_address(u8 *address);
extern g7_modesw_t g7_sw;
static u8 g7_sw_pos = G7_SW_UNKNOWN;
static u8 g7_host_pin;            /* 0 = follow switch, else role + 1 */
static volatile u8 g7_role_apply; /* role changed: act in g7_bt_poll */
volatile u32 g7_role_switches;

static uint8_t g7_role_wanted(void)
{
    return g7_host_pin ? (uint8_t)(g7_host_pin - 1u) : g7_modesw_role(g7_sw_pos);
}

static void g7_role_update(void)
{
    uint8_t r = g7_role_wanted();
    if (r != g7_lk_get_role()) {
        g7_lk_set_role(r);
        g7_role_switches++;
        g7_log("bthost: role -> %s", r == G7_LKREC_ROLE_DONGLE ? "dongle" : "host");
        g7_role_apply = 1;
    }
}

void g7_bt_switch_changed(unsigned pos)
{
    g7_sw_pos = (u8)pos;
    g7_log("bthost: switch %s (raw %d)", g7_modesw_name(pos), (int)g7_sw.raw);
    g7_role_update();
}

/* ---- Paging and re-paging while down (notes/21) --------------------------
 * Our hosts never page us (the dongle by design, macOS rarely), so with no
 * link the controller pages the newest pairing of the current role, for
 * G7_REPAGE_WINDOW_MS after the link went down (or boot, Home, `btconn`, a
 * switch move).  Without a pairing of this role it stays discoverable.
 * - Lost link (Connection Timeout 0x08, LMP timeout, instant passed): page
 *   G7_LOSS_PAGE_MS after the teardown.  The SDK's own immediate page was
 *   refused (rc 3) and nothing followed until the 8 s fallback.
 * - Page ended without a link: the next one after G7_REPAGE_GAP_MS.
 * - Page command refused: again after G7_PAGE_RETRY_MS (G7_PAGE_RETRIES).
 * - Page with no result after G7_PAGE_STUCK_MS: cancelled, next after the gap.
 * - Otherwise (a host ended the link, missed events): every G7_REPAGE_MS.
 * Register: notes/16 §3. */
#define G7_REPAGE_MS         8000u    /* fallback when nothing is scheduled */
#define G7_REPAGE_GAP_MS     300u     /* scan gap between back-to-back pages */
#define G7_REPAGE_WINDOW_MS  300000u  /* then give up until Home */
#define G7_LOSS_PAGE_MS      40u      /* lost link: teardown done, page */
#define G7_PAGE_RETRY_MS     100u     /* page command refused: retry */
#define G7_PAGE_RETRIES      10u
#define G7_PAGE_STUCK_MS     3600u    /* page timeout 2560 ms + margin */
extern int g7_lk_last_addr(uint8_t out[6]);
static volatile u8 g7_repage_restart = 1;  /* start a window at boot */
static u8 g7_repage_on;
static uint32_t g7_repage_t0, g7_repage_last;
volatile u32 g7_repage_n;
static volatile u8 g7_page_end;       /* failed CONNECTION_COMPLETE seen */
static volatile u8 g7_page_end_status;
static uint32_t g7_page_t_start;
static u8 g7_page_logs;

/* Who asked for a page (logged): I = BT init, C = btconn/Home/role,
 * L = lost link, G = after a failed page, R = fallback, X = tx-stall
 * recovery, U = unknown. */
volatile u8 g7_page_src = 'U';
volatile u32 g7_page_starts, g7_page_refused, g7_page_cancels, g7_loss_pages;
static volatile u8 g7_pg_inflight;    /* a page is out: its result first */
static volatile uint32_t g7_pg_t;     /* when it went out */
static volatile u8 g7_pg_due;         /* a page is wanted at g7_pg_at */
static volatile uint32_t g7_pg_at;
static volatile u8 g7_pg_why = 'R';
static u8 g7_pg_tries;                /* refused in a row */
static volatile uint32_t g7_link_up_ms;  /* last successful Connection Complete */

/* Every page goes through here: the newest pairing of the current role from
 * our link-key store (the library's VM "last device" ignores the role).
 * Returns -1 without such a pairing, else the command's rc (0 = paging). */
int g7_bt_page_last(void)
{
    static u8 addr[6];   /* the library may keep the pointer */
    char src[2] = {(char)g7_page_src, 0};
    g7_page_src = 'U';
    if (!g7_lk_last_addr(addr)) {
        return -1;
    }
    int rc = user_send_cmd_prepare(USER_CTRL_START_CONNEC_VIA_ADDR, 6, addr);
    g7_page_starts++;
    if (rc == 0) {
        g7_pg_t = (uint32_t)jiffies_msec();
        g7_pg_inflight = 1;
    } else {
        g7_page_refused++;
    }
    g7_log("bt: page start src=%s rc=%d", src, rc);
    return rc;
}

static void g7_pg_schedule(u8 why, uint32_t delay_ms)
{
    g7_pg_at = (uint32_t)jiffies_msec() + delay_ms;
    g7_pg_why = why;
    g7_pg_due = 1;
}

/* A lost link: from g7_comm_edr.c (Connection Timeout as a connection
 * delete or a failed Connection Complete) and from the Disconnection
 * Complete below, which re-arms it so the page follows the teardown. */
void g7_bt_link_lost(void)
{
    g7_repage_on = 1;
    g7_repage_t0 = (uint32_t)jiffies_msec();
    g7_pg_tries = 0;
    g7_pg_schedule('L', G7_LOSS_PAGE_MS);
}

static int g7_reason_is_loss(u32 r)
{
    return r == ERROR_CODE_CONNECTION_TIMEOUT || r == 0x22u /* LMP response timeout */ ||
           r == 0x28u /* instant passed */;
}

volatile uint32_t g7_bt_halted;

int g7_bt_link_up(void)
{
    return (g7_bt_conn || g7_bt_acl_up) ? 1 : 0;
}

int g7_bt_pairing(void)
{
    extern int g7_lk_last_addr(uint8_t out[6]);
    uint8_t a[6];
    return (g7_bt_ready && !g7_bt_link_up() && !g7_lk_last_addr(a)) ? 1 : 0;
}

void g7_bt_halt(void)
{
    g7_bt_halted = 1;
    g7_repage_on = 0;
    g7_pg_due = 0;
    g7_recover_reconnect = 0;
    if (!g7_bt_started) {
        return;
    }
    if (g7_bt_link_up()) {
        /* Alone first: queued behind the scan-off commands it was dropped
         * on the C2 (gp_power.c); scan goes off once the link is down. */
        user_send_cmd_prepare(USER_CTRL_DISCONNECTION_HCI, 0, NULL);
    } else {
        if (g7_pg_inflight) {
            user_send_cmd_prepare(USER_CTRL_PAGE_CANCEL, 0, NULL);
            g7_pg_inflight = 0;
        }
        bt_wait_phone_connect_control_ext(0, 0);
    }
}

static void g7_repage_poll(u8 connected, uint32_t now_ms)
{
    if (!g7_bt_ready || g7_bt_halted) {
        return;
    }
    if (connected || g7_bt_acl_up) {
        g7_repage_on = 1;
        g7_repage_t0 = now_ms;
        g7_repage_last = now_ms;
        g7_repage_restart = 0;
        g7_pg_due = 0;
        g7_pg_inflight = 0;
        g7_pg_tries = 0;
        return;
    }
    if (g7_repage_restart) {
        /* The caller pages right now (btconn / role change / INIT_OK). */
        g7_repage_restart = 0;
        g7_repage_on = 1;
        g7_repage_t0 = now_ms;
        g7_repage_last = now_ms;
        g7_page_t_start = now_ms;
        g7_page_logs = 0;
        g7_pg_due = 0;
        return;
    }
    if (g7_page_end) {
        /* Page ended without a link: next one after a short scan gap. */
        g7_page_end = 0;
        g7_pg_inflight = 0;
        if (g7_page_logs < 3u) {
            g7_page_logs++;
            g7_log("bt: page ended status=%02x after %u ms", (unsigned)g7_page_end_status,
                   (unsigned)(now_ms - g7_page_t_start));
        }
        if (!g7_pg_due) {
            g7_pg_schedule('G', G7_REPAGE_GAP_MS);
        }
    }
    if (g7_pg_inflight) {
        if ((uint32_t)(now_ms - g7_pg_t) < G7_PAGE_STUCK_MS) {
            return;
        }
        g7_pg_inflight = 0;
        g7_page_cancels++;
        g7_log("bt: page with no result after %u ms: cancelled", (unsigned)(now_ms - g7_pg_t));
        user_send_cmd_prepare(USER_CTRL_PAGE_CANCEL, 0, NULL);
        g7_pg_schedule('G', G7_REPAGE_GAP_MS);
        return;
    }
    if (!g7_repage_on) {
        g7_pg_due = 0;
        return;
    }
    if ((uint32_t)(now_ms - g7_repage_t0) > G7_REPAGE_WINDOW_MS) {
        g7_repage_on = 0;
        g7_pg_due = 0;
        g7_log("bt: reconnect window over (%u pages); press Home to retry",
               (unsigned)g7_repage_n);
        return;
    }
    u8 why;
    if (g7_pg_due) {
        if ((int32_t)(now_ms - g7_pg_at) < 0) {
            return;
        }
        why = g7_pg_why;
    } else if ((uint32_t)(now_ms - g7_repage_last) >= G7_REPAGE_MS) {
        why = 'R';
    } else {
        return;
    }
    g7_pg_due = 0;
    g7_repage_last = now_ms;
    g7_page_t_start = now_ms;
    g7_page_src = why;
    int rc = g7_bt_page_last();
    if (rc < 0) {
        return;   /* no pairing of this role: discoverable (comm_edr) */
    }
    g7_repage_n++;
    if (why == 'L') {
        g7_loss_pages++;
    }
    if (rc > 0 && ++g7_pg_tries <= G7_PAGE_RETRIES) {
        g7_pg_schedule(why, G7_PAGE_RETRY_MS);
    } else if (rc == 0) {
        g7_pg_tries = 0;
    }
}

/* In g7_bt_poll: a link to a host of the other role is dropped (the tx-watch
 * recovery then pages this role's host); with no link, page directly. */
static void g7_role_poll(u8 connected)
{
    /* Halted (powering off, or the switch went to the middle): no role move,
     * which would page the other role's host. */
    if (!g7_role_apply || !g7_bt_ready || g7_bt_halted) {
        return;
    }
    g7_role_apply = 0;
    if (connected || g7_bt_acl_up) {
        u8 a[6];
        bt_comm_edr_get_remote_address(a);
        if (g7_lk_role_of(a) != (int)g7_lk_get_role()) {
            g7_log("bthost: dropping link of the other role");
            user_send_cmd_prepare(USER_CTRL_DISCONNECTION_HCI, 0, NULL);
            g7_recover_reconnect = 1;
        }
    } else {
        g7_bt_conn_req = 1;
    }
}
volatile u32 g7_bt_hid_hold;

static void g7_bt_hid_retry(u8 connected, uint32_t now_ms)
{
    static uint32_t t0;
    static u8 waiting, tries;
    if (connected || !g7_bt_acl_up) {
        waiting = 0;
        tries = 0;
        return;
    }
    /* #20: the host is opening HID itself (pairing / host-initiated connect)
     * when the lib's conn record already holds a ctrl or intr cid.  Initiating
     * our own HID channels then collides (macOS refuses them, STATUS 530) and
     * the HCI disconnect fallback kills a working session.  Hold off. */
    {
        const u8 *c = g7_lib_hid_conn();
        if (c && (c[14] & 1u) &&
            (c[16] | c[17] | c[18] | c[19])) {
            waiting = 0;
            g7_bt_hid_hold++;
            return;
        }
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
            g7_page_src = 'X';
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

/* ---- Bisect #8: app_core taskq probe -------------------------------------
 * Our app_core task is a custom loop, not the SDK app_core message loop.  If
 * the BT stack / sys_event / sys_timer post Q_EVENT/Q_CALLBACK messages to
 * "app_core", they sit in our queue unprocessed.  Drain (non-blocking) and
 * record them WITHOUT dispatching, so `bt` shows what the SDK expects us to
 * run.  OS_TASKQ comes from os/os_error.h (enum value 13). */
#define G7_OS_TASKQ OS_TASKQ
volatile uint32_t g7_q_total;
volatile uint32_t g7_q_by_type[5];   /* MSG, EVENT, CALLBACK, USER, other */
volatile uint32_t g7_q_last_rc;
static int g7_q_ring[4][4];
static volatile uint32_t g7_q_seq;

static void g7_bt_drain_q(void)
{
    int msg[8];
    for (int n = 0; n < 8; n++) {
        for (int i = 0; i < 8; i++) {
            msg[i] = 0;
        }
        int rc = os_taskq_accept(8, msg);
        g7_q_last_rc = (uint32_t)rc;
        if (rc != G7_OS_TASKQ) {
            return;
        }
        g7_q_total++;
        uint32_t t = ((uint32_t)msg[0] >> 20) & 0xfu;  /* Q_MSG=1..Q_USER=4 */
        g7_q_by_type[(t >= 1u && t <= 4u) ? t - 1u : 4u]++;
        uint32_t k = g7_q_seq++ & 3u;
        for (int i = 0; i < 4; i++) {
            g7_q_ring[k][i] = msg[i];
        }
    }
}

static uint32_t g7_lq_mon_until, g7_lq_mon_t;
static uint32_t g7_lq_mon_prev[5];   /* reports, slow, lost, downs, rssi_n */
static int32_t g7_lq_mon_prev_sum;

static uint32_t g7_lq_slow(void)      /* delays >= 50 ms */
{
    return g7_lq.delay_hist[4] + g7_lq.delay_hist[5] + g7_lq.delay_hist[6];
}

static void g7_lq_mon_mark(void)
{
    g7_lq_mon_prev[0] = g7_lq.reports;
    g7_lq_mon_prev[1] = g7_lq_slow();
    g7_lq_mon_prev[2] = g7_lq.lost_taps;
    g7_lq_mon_prev[3] = g7_lq.link_downs;
    g7_lq_mon_prev[4] = g7_lq.rssi_n;
    g7_lq_mon_prev_sum = g7_lq.rssi_sum;
    g7_lq.sec_delay_max = 0;
    g7_lq.sec_rssi_min = 127;
}

/* Signal strength 10x a second, and the `lq mon` line once a second. */
static void g7_lq_poll(uint32_t now_ms, u8 connected)
{
    static uint32_t rssi_t;
    if (connected && (uint32_t)(now_ms - rssi_t) >= 100u) {
        u8 a[6];
        rssi_t = now_ms;
        bt_comm_edr_get_remote_address(a);
        g7_lq_rssi(&g7_lq, bredr_get_rssi_for_address(a));
    }
    if (!g7_lq_mon_until || (uint32_t)(now_ms - g7_lq_mon_t) < 1000u) {
        return;
    }
    g7_lq_mon_t = now_ms;
    uint32_t n = g7_lq.rssi_n - g7_lq_mon_prev[4];
    int avg = n ? (int)((g7_lq.rssi_sum - g7_lq_mon_prev_sum) / (int32_t)n) : 0;
    g7_log("lq %u: rep %u slow %u dmax %u lost %u rssi %d/%d up %u downs %u",
           (unsigned)((now_ms - g7_lq.t0_ms) / 1000u),
           (unsigned)(g7_lq.reports - g7_lq_mon_prev[0]),
           (unsigned)(g7_lq_slow() - g7_lq_mon_prev[1]),
           (unsigned)g7_lq.sec_delay_max,
           (unsigned)(g7_lq.lost_taps - g7_lq_mon_prev[2]),
           n ? (int)g7_lq.sec_rssi_min : 0, avg, (unsigned)connected,
           (unsigned)(g7_lq.link_downs - g7_lq_mon_prev[3]));
    g7_lq_mon_mark();
    if ((int32_t)(now_ms - g7_lq_mon_until) >= 0) {
        g7_lq_mon_until = 0;
        g7_log("lq: monitor off");
    }
}

static void g7_lq_print(uint32_t now_ms)
{
    g7_log("lq: %u s, reports %u, link downs %u (last reason %02x), presses while down %u, lost taps %u",
           (unsigned)((now_ms - g7_lq.t0_ms) / 1000u), (unsigned)g7_lq.reports,
           (unsigned)g7_lq.link_downs, (unsigned)g7_lq.last_down_reason,
           (unsigned)g7_lq.down_presses, (unsigned)g7_lq.lost_taps);
    g7_log("lq: delay ms <6:%u <12:%u <25:%u <50:%u <100:%u <250:%u >=250:%u max=%u n=%u",
           (unsigned)g7_lq.delay_hist[0], (unsigned)g7_lq.delay_hist[1],
           (unsigned)g7_lq.delay_hist[2], (unsigned)g7_lq.delay_hist[3],
           (unsigned)g7_lq.delay_hist[4], (unsigned)g7_lq.delay_hist[5],
           (unsigned)g7_lq.delay_hist[6], (unsigned)g7_lq.delay_max, (unsigned)g7_lq.delay_n);
    g7_log("lq: rssi dBm >=-50:%u >=-60:%u >=-70:%u >=-80:%u >=-90:%u <-90:%u min=%d avg=%d max=%d n=%u",
           (unsigned)g7_lq.rssi_hist[0], (unsigned)g7_lq.rssi_hist[1],
           (unsigned)g7_lq.rssi_hist[2], (unsigned)g7_lq.rssi_hist[3],
           (unsigned)g7_lq.rssi_hist[4], (unsigned)g7_lq.rssi_hist[5],
           g7_lq.rssi_n ? (int)g7_lq.rssi_min : 0,
           g7_lq.rssi_n ? (int)(g7_lq.rssi_sum / (int32_t)g7_lq.rssi_n) : 0,
           g7_lq.rssi_n ? (int)g7_lq.rssi_max : 0, (unsigned)g7_lq.rssi_n);
}

void g7_bt_poll(uint32_t now_ms)
{
    g7_bt_drain_q();
    u8 connected = edr_hid_is_connected() ? 1u : 0u;
    g7_bt_conn = connected;
    g7_bt_tx_busy = edr_hid_is_busy() ? 1u : 0u;
    g7_mirror_hid_errs();
    g7_lq_poll(now_ms, connected);

    {
        /* Persist new/deleted pairings to the EEPROM region (app_core). */
        extern volatile uint32_t g7_lk_dirty;
        extern void g7_lk_persist(void);
        static uint32_t lk_t;
        if (g7_lk_dirty && (uint32_t)(now_ms - lk_t) >= 1000u) {
            lk_t = now_ms;
            g7_lk_persist();
        }
    }
    g7_role_poll(connected);
    g7_repage_poll(connected, now_ms);
    if (g7_bt_halted) {
        /* Powering off: no HID retry, stall recovery or btconn page. */
        g7_bt_conn_req = 0;
        return;
    }
    if (g7_bt_conn_req) {
        g7_bt_conn_req = 0;
        g7_repage_restart = 1;
        if (connected || g7_bt_acl_up) {
            g7_log("btconn: already connected (hid=%u acl=%u)", connected, g7_bt_acl_up);
        } else {
            g7_page_src = 'C';
            int rc = bt_connect_phone_back_start();
            g7_log("btconn: rc=%d role=%s", rc,
                   g7_lk_get_role() == G7_LKREC_ROLE_DONGLE ? "dongle" : "host");
            if (!rc) {
                /* No pairing of this role: discoverable + connectable. */
                bt_wait_phone_connect_control(1);
            }
        }
    }
    g7_bt_hid_retry(connected, now_ms);
    g7_bt_tx_watch(connected, now_ms);
}

/* ---- Stack events -------------------------------------------------------- */
/* Every BT event, one line each (S = status, H = HCI, L = controller link
 * event), plus the HCI trace below: at most 160 lines per 10 s together.
 * CDC `btevlog 0|1` (RAM, default on).  Reconnect timing work, notes/21. */
volatile u8 g7_bt_evlog = 1;

static int g7_evlog_ok(void)
{
    static u32 win_ms, n;
    if (!g7_bt_evlog) {
        return 0;
    }
    u32 now = (u32)jiffies_msec();
    if ((u32)(now - win_ms) > 10000u) {
        win_ms = now;
        n = 0;
    }
    return ++n <= 160u;
}

static void g7_evlog(char kind, u32 ev, u32 val)
{
    if (!g7_evlog_ok()) {
        return;
    }
    char k[2] = {kind, 0};
    g7_log("bt: ev %s %02x v=%02x", k, (unsigned)ev, (unsigned)val);
}

/* ---- Link trace (notes/21: fresh links dying ~0.25 s after connecting) -----
 * Pass-through hooks (--wrap), logged under `btevlog`:
 * - every HCI event the host stack receives: code, length and the fields
 *   that carry no address or key (others: code and length only);
 * - the controller task's link events (lmp_event_handler; 4 = role switch
 *   machine, 12 = TX power request, 15 = AFH map, ...) except 5 (LMP PDU
 *   received) and 11 (completed packets), which are only counted. */
extern void __real_hci_event_handler(u8 *packet);
extern void __real_lmp_event_handler(u32 *msg);
volatile u32 g7_lmp_ev_n[16];

void __wrap_lmp_event_handler(u32 *msg)
{
    u32 t = msg[1];
    g7_lmp_ev_n[t & 15u]++;
    if (t != 5u && t != 11u) {
        g7_evlog('L', t, msg[2]);
    }
    __real_lmp_event_handler(msg);
}

/* ---- Role switch on links the controller pages (notes/21, notes/24) --------
 * The SDK link manager asks to become slave on every link it pages when the
 * local LMP feature "role switch" is on (lmp_master_init: conn+139 from
 * hci_param[121] bit 0x20; lmp_master_stage_conn -> lmp_master_tx_role_switch_req;
 * the stack's own Create Connection passes allow_role_switch 0, so that is
 * not it; read from btctrler.a bitcode 2026-12-26). About 1 in 20 of those
 * switches fail on the receiver link (Role Change 0x35, supervision timeout
 * 0.5 s later, re-page 2-3 s). With the feature off on receiver pages the
 * controller stays master and nobody asks to switch: 43 of 43 connects, no
 * drops, ~0.3 s faster (HYPOTHESES, notes/21), so that is the default.
 * `btrs [0|1|lib]`: the feature for pages to the receiver (dongle role): 0 =
 * off (default), 1 = on, lib = never touched (the stack's own behaviour, as
 * before 2026-12-26). Pages to a computer (host role) always get it on: the
 * library default, unchanged. RAM only (every boot starts at 0). */
#define G7_RS_LIB 2u
extern void lmp_hci_set_role_switch_supported(bool enable);
volatile u8 g7_rs_dongle = 0u;
volatile u8 g7_rs_last_feat = 0xFFu, g7_rs_last_arg = 0xFFu;
volatile u32 g7_rs_pages;
extern void __real_lmp_hci_create_connection(const u8 *addr, u16 packet_type, u8 repetition_mode,
                                             u8 reserved, u16 clk_offset, u8 allow_role_switch);

void __wrap_lmp_hci_create_connection(const u8 *addr, u16 packet_type, u8 repetition_mode,
                                      u8 reserved, u16 clk_offset, u8 allow_role_switch)
{
    g7_rs_last_arg = allow_role_switch;
    if (g7_rs_dongle != G7_RS_LIB) {
        u8 on = g7_lk_get_role() == G7_LKREC_ROLE_DONGLE ? g7_rs_dongle : 1u;
        lmp_hci_set_role_switch_supported(on ? true : false);
        g7_rs_last_feat = on;
    }
    g7_rs_pages++;
    if (g7_evlog_ok()) {
        g7_log("bt: page, role switch feature %s, allow_role_switch %u",
               g7_rs_dongle == G7_RS_LIB ? "as the stack" : (g7_rs_last_feat ? "on" : "off"),
               (unsigned)allow_role_switch);
    }
    __real_lmp_hci_create_connection(addr, packet_type, repetition_mode, reserved, clk_offset,
                                     allow_role_switch);
}

static void g7_hci_trace(const u8 *p)
{
    static const char hx[] = "0123456789abcdef";
    u32 code = p[0], len = p[1];
    const u8 *q = p + 2;
    u32 a = 0, na = 0, b = 0, nb = 0;   /* show q[a, a+na) and q[b, b+nb) */
    switch (code) {
    case 0x13: case 0x02: case 0x22: case 0x2f:   /* packets done, inquiry */
        return;
    case 0x0e:                                    /* command complete: failures */
        if (len < 4u || q[3] == 0u) {
            return;
        }
        na = 4;
        break;
    case 0x03: na = 3; b = 9; nb = 2; break;      /* status handle | type enc */
    case 0x04: b = 6; nb = 4; break;              /* class, link type */
    case 0x07: case 0x36: na = 1; break;          /* status */
    case 0x12: na = 1; b = 7; nb = 1; break;      /* status | new role */
    case 0x18: b = 22; nb = 1; break;             /* key type */
    case 0x20: b = 6; nb = 1; break;              /* page scan rep. mode */
    case 0x32: b = 6; nb = 3; break;              /* io cap, oob, auth req */
    case 0x3d: b = 6; nb = 8; break;              /* host features */
    case 0x05: case 0x06: case 0x08: case 0x09: case 0x0a: case 0x0b:
    case 0x0c: case 0x0f: case 0x14: case 0x1b: case 0x1d: case 0x23:
    case 0x30: case 0x38:
        na = 12;
        break;
    default:
        break;
    }
    if (!g7_evlog_ok()) {
        return;
    }
    char t[(12 + 8) * 3 + 4];
    u32 k = 0;
    for (u32 i = a; i < a + na && i < len; i++) {
        t[k++] = ' ';
        t[k++] = hx[q[i] >> 4];
        t[k++] = hx[q[i] & 15u];
    }
    if (nb) {
        t[k++] = ' ';
        t[k++] = '|';
        for (u32 i = b; i < b + nb && i < len; i++) {
            t[k++] = ' ';
            t[k++] = hx[q[i] >> 4];
            t[k++] = hx[q[i] & 15u];
        }
    }
    t[k] = 0;
    g7_log("hci: %02x [%u]%s", (unsigned)code, (unsigned)len, t);
}

void __wrap_hci_event_handler(u8 *packet)
{
    if (packet && g7_bt_evlog) {
        g7_hci_trace(packet);
    }
    __real_hci_event_handler(packet);
}

static void g7_bt_event_handler(struct sys_event *e)
{
    if (e->type != SYS_BT_EVENT) {
        return;
    }
    g7_bt_events++;
    bt_comm_edr_sniff_clean();

    if ((u32)e->arg == SYS_BT_EVENT_TYPE_CON_STATUS) {
        struct bt_event *bt = &e->u.bt;
        g7_evlog('S', bt->event, bt->value);
        if (bt->event == BT_STATUS_INIT_OK) {
            g7_log("bt: init ok");
            btstack_edr_start_after_init(0);
            g7_page_src = 'I';
            if (!bt_connect_phone_back_start()) {
                bt_wait_phone_connect_control(1);
            }
            g7_bt_ready = 1;
        } else {
            bt_comm_edr_status_event_handler(bt);
        }
    } else if ((u32)e->arg == SYS_BT_EVENT_TYPE_HCI_STATUS) {
        struct bt_event *bt = &e->u.bt;
        g7_evlog('H', bt->event, bt->value);
        if (bt->event == HCI_EVENT_CONNECTION_COMPLETE) {
            g7_bt_acl_up = (bt->value == ERROR_CODE_SUCCESS) ? 1u : 0u;
            g7_pg_inflight = 0;
            if (bt->value == ERROR_CODE_SUCCESS) {
                g7_link_up_ms = (uint32_t)jiffies_msec();
            } else {
                g7_page_end_status = (u8)bt->value;
                g7_page_end = 1;
            }
        } else if (bt->event == HCI_EVENT_DISCONNECTION_COMPLETE) {
            g7_bt_acl_up = 0;
            g7_lq_link_down(&g7_lq, (u8)bt->value);
            g7_log("bt: link down reason=%02x after %u ms up", (unsigned)bt->value,
                   (unsigned)((uint32_t)jiffies_msec() - g7_link_up_ms));
            if (g7_reason_is_loss(bt->value)) {
                g7_bt_link_lost();
            }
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
    if (strncmp(cmd, "lq", 2) == 0 && (cmd[2] == 0 || cmd[2] == ' ')) {
        const char *p = cmd + 2;
        uint32_t now = (uint32_t)jiffies_msec();
        while (*p == ' ') {
            p++;
        }
        if (strncmp(p, "reset", 5) == 0) {
            g7_lq_reset(&g7_lq, now);
            g7_lq_mon_mark();
            g7_log("lq: counters reset");
        } else if (strncmp(p, "mon", 3) == 0) {
            p += 3;
            while (*p == ' ') {
                p++;
            }
            unsigned secs = 0;
            while (*p >= '0' && *p <= '9') {
                secs = secs * 10u + (unsigned)(*p++ - '0');
            }
            if (!secs) {
                g7_lq_mon_until = 0;
                g7_log("lq: monitor off");
            } else {
                if (secs > 3600u) {
                    secs = 3600u;
                }
                g7_lq_mon_mark();
                g7_lq_mon_t = now;
                g7_lq_mon_until = now + secs * 1000u;
                g7_log("lq: monitor on for %u s: rep = reports sent, slow = delays >= 50 ms, "
                       "dmax = longest delay ms, lost = taps never seen, rssi = min/avg dBm", secs);
            }
        } else if (*p == 0) {
            g7_lq_print(now);
        } else {
            g7_log("lq: usage: lq | lq reset | lq mon <seconds> (0 = off)");
        }
        return;
    }
    if (strncmp(cmd, "btevlog", 7) == 0) {
        const char *p = cmd + 7;
        while (*p == ' ') {
            p++;
        }
        if (*p == '0' || *p == '1') {
            g7_bt_evlog = (u8)(*p - '0');
        }
        g7_log("btevlog: %u; pages %u (refused %u, cancelled %u, after loss %u); "
               "link ev role %u txpwr %u afh %u",
               (unsigned)g7_bt_evlog, (unsigned)g7_page_starts, (unsigned)g7_page_refused,
               (unsigned)g7_page_cancels, (unsigned)g7_loss_pages, (unsigned)g7_lmp_ev_n[4],
               (unsigned)g7_lmp_ev_n[12], (unsigned)g7_lmp_ev_n[15]);
        return;
    }
    if (strncmp(cmd, "bthost", 6) == 0) {
        const char *p = cmd + 6;
        while (*p == ' ') {
            p++;
        }
        if (strncmp(p, "auto", 4) == 0) {
            g7_host_pin = 0;
        } else if (strncmp(p, "host", 4) == 0) {
            g7_host_pin = 1u + G7_LKREC_ROLE_HOST;
        } else if (strncmp(p, "dongle", 6) == 0) {
            g7_host_pin = 1u + G7_LKREC_ROLE_DONGLE;
        } else if (*p) {
            g7_log("bthost: usage: bthost [auto|host|dongle]");
            return;
        }
        g7_role_update();
        g7_log("bthost: switch=%s raw=%d %s role=%s switches=%u",
               g7_modesw_name(g7_sw_pos), (int)g7_sw.raw,
               g7_host_pin ? "pinned" : "auto",
               g7_lk_get_role() == G7_LKREC_ROLE_DONGLE ? "dongle" : "host",
               (unsigned)g7_role_switches);
        {
            extern volatile uint32_t g7_lk_zero_puts;
            g7_log("bthost: zero-key puts ignored=%u repages=%u window=%s",
                   (unsigned)g7_lk_zero_puts, (unsigned)g7_repage_n,
                   g7_repage_on ? "on" : "over");
        }
        for (uint32_t i = 0; i < G7_LKREC_SLOTS; i++) {
            u8 used, role;
            uint32_t seq;
            if (g7_lk_slot_info(i, &used, &role, &seq) && used) {
                g7_log("bthost: slot %u role=%s seq=%u", (unsigned)i,
                       role == G7_LKREC_ROLE_DONGLE ? "dongle" : "host", (unsigned)seq);
            }
        }
        return;
    }
    if (strncmp(cmd, "btrs", 4) == 0) {
        const char *p = cmd + 4;
        while (*p == ' ') {
            p++;
        }
        if (*p == '0' || *p == '1') {
            g7_rs_dongle = (u8)(*p - '0');
        } else if (strncmp(p, "lib", 3) == 0) {
            if (g7_rs_dongle != G7_RS_LIB) {
                lmp_hci_set_role_switch_supported(true);   /* the library's own state */
            }
            g7_rs_dongle = G7_RS_LIB;
        }
        g7_log("btrs: role switch feature on receiver pages %s; last page feature %u allow %u, "
               "pages %u, role changes %u",
               g7_rs_dongle == G7_RS_LIB ? "as the stack" : (g7_rs_dongle ? "on" : "off"),
               (unsigned)g7_rs_last_feat, (unsigned)g7_rs_last_arg, (unsigned)g7_rs_pages,
               (unsigned)g7_role_switches);
        return;
    }
    if (strncmp(cmd, "btconn", 6) == 0) {
        g7_bt_request_reconnect();
        g7_log("bt: reconnect requested");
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
    if (strncmp(cmd, "bt id", 5) == 0 && (cmd[5] == 0 || cmd[5] == ' ')) {
        const char *p = cmd + 5;
        while (*p == ' ') {
            p++;
        }
        if (*p) {
            unsigned i;
            for (i = 0; i < G7_BT_IDENT_N; i++) {
                if (strcmp(p, g7_bt_idents[i].tag) == 0) {
                    break;
                }
            }
            if (i == G7_BT_IDENT_N) {
                g7_log("bt id: unknown \"%s\" (gamesir | vizier | 3e)", p);
                return;
            }
            g7_bt_id_set(i);
        }
        const struct g7_bt_ident *id = g7_bt_ident();
        g7_log("bt id: %s %04x:%04x v%04x src %u (next BT start: `reset`, then remove "
               "and pair again on the host; power-off returns to gamesir)",
               id->tag, (unsigned)id->vid, (unsigned)id->pid, (unsigned)id->ver,
               (unsigned)id->src);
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
        {
            extern volatile u16 g7_sniff_actual, g7_sniff_req_in, g7_sniff_req_out, g7_sniff_off;
            extern volatile u32 g7_sniff_hook_n, g7_sniff_neg_n;
            extern volatile u32 g7_sniff_upd_n, g7_sniff_state;
            g7_log("bt: sniff actual=%u slots (n=%u) neg=%u in=%u out=%u off=%u upd=%u state=%u",
                   (unsigned)g7_sniff_actual, (unsigned)g7_sniff_hook_n,
                   (unsigned)g7_sniff_neg_n, (unsigned)g7_sniff_req_in,
                   (unsigned)g7_sniff_req_out, (unsigned)g7_sniff_off,
                   (unsigned)g7_sniff_upd_n, (unsigned)g7_sniff_state);
            g7_log("bt: tx lat ms <3:%u <6:%u <12:%u <25:%u <50:%u >=50:%u max=%u",
                   (unsigned)g7_tx_lat_hist[0], (unsigned)g7_tx_lat_hist[1],
                   (unsigned)g7_tx_lat_hist[2], (unsigned)g7_tx_lat_hist[3],
                   (unsigned)g7_tx_lat_hist[4], (unsigned)g7_tx_lat_hist[5],
                   (unsigned)g7_tx_lat_max);
            g7_log("bt: tx gap ms <3:%u <6:%u <12:%u <25:%u <50:%u >=50:%u",
                   (unsigned)g7_tx_gap_hist[0], (unsigned)g7_tx_gap_hist[1],
                   (unsigned)g7_tx_gap_hist[2], (unsigned)g7_tx_gap_hist[3],
                   (unsigned)g7_tx_gap_hist[4], (unsigned)g7_tx_gap_hist[5]);
        }
        g7_log("bt: mac=%02x:%02x:%02x:%02x:%02x:%02x name=%s",
               g7_bt_mac[0], g7_bt_mac[1], g7_bt_mac[2], g7_bt_mac[3],
               g7_bt_mac[4], g7_bt_mac[5], g7_bt_name);
        {
            extern volatile uint32_t g7_sev_total, g7_sev_bt, g7_sev_seq;
            extern volatile uint32_t g7_sev_ring[8][2];
            uint32_t seq = g7_sev_seq;
            g7_log("sev: total=%u bt=%u", (unsigned)g7_sev_total,
                   (unsigned)g7_sev_bt);
            uint32_t n = seq < 8u ? seq : 8u;
            for (uint32_t j = 0; j < n; j++) {
                uint32_t k = (seq - n + j) & 7u;
                g7_log("sev[%u]: %08x %08x", (unsigned)(seq - n + j),
                       (unsigned)g7_sev_ring[k][0],
                       (unsigned)g7_sev_ring[k][1]);
            }
        }
        {
            struct g7_task_rec { char name[9]; uint8_t prio; int8_t rc;
                                 uint16_t stack; };
            extern volatile uint32_t g7_task_n;
            extern struct g7_task_rec g7_task_tab[16];
            uint32_t tn = g7_task_n < 16u ? g7_task_n : 16u;
            for (uint32_t j = 0; j < tn; j++) {
                g7_log("task[%u]: %s prio=%u stk=%u rc=%d", (unsigned)j,
                       g7_task_tab[j].name, (unsigned)g7_task_tab[j].prio,
                       (unsigned)g7_task_tab[j].stack, (int)g7_task_tab[j].rc);
            }
            extern volatile uint32_t g7_tq_total, g7_tq_fail, g7_tq_seq;
            extern volatile uint32_t g7_tq_ring[8][3];
            uint32_t seq = g7_tq_seq;
            g7_log("tq: total=%u fail=%u", (unsigned)g7_tq_total,
                   (unsigned)g7_tq_fail);
            uint32_t n = seq < 8u ? seq : 8u;
            for (uint32_t j = 0; j < n; j++) {
                uint32_t k = (seq - n + j) & 7u;
                uint32_t nm = g7_tq_ring[k][0];
                char c4[5];
                for (int i = 0; i < 4; i++) {
                    uint8_t ch = (uint8_t)(nm >> (8 * i));
                    c4[i] = (ch >= 0x20u && ch < 0x7fu) ? (char)ch : '.';
                }
                c4[4] = 0;
                g7_log("tq[%u]: %s %08x type=%08x rc=%d",
                       (unsigned)(seq - n + j), c4, (unsigned)nm,
                       (unsigned)g7_tq_ring[k][1], (int)g7_tq_ring[k][2]);
            }
        }
        {
            extern volatile uint32_t g7_btctrler_entered, g7_irq_n;
            extern volatile uint32_t g7_irq_tab[16][2];
            extern volatile uint32_t g7_pend_in[2], g7_pend_out[2],
                g7_pend_last_msg[2];
            extern volatile uint32_t g7_ctrl_n, g7_ctrl_ring[8][2];
            g7_log("out: n=%u", (unsigned)g7_out_n);
            for (uint32_t oi = (g7_out_n > 8 ? g7_out_n - 8 : 0); oi < g7_out_n; oi++) {
                g7_log("out[%u]: %08x sz/ch=%08x", (unsigned)oi,
                       (unsigned)g7_out_ring[oi & 7][0], (unsigned)g7_out_ring[oi & 7][1]);
            }
            for (int si = 0; si < 4 && si < (int)g7_out_n; si++) {
                const volatile u8 *q = g7_conn_snap[si];
                g7_log("conn@out%d: addr %02x%02x%02x%02x%02x%02x fl=%02x ctrl=%04x int=%04x +20=%04x +22=%04x",
                       si, q[6], q[7], q[8], q[9], q[10], q[11], q[14],
                       q[16] | (q[17] << 8), q[18] | (q[19] << 8),
                       q[20] | (q[21] << 8), q[22] | (q[23] << 8));
            }
            g7_log("ctrl: n=%u cid_fixups=%u hid_hold=%u", (unsigned)g7_ctrl_n,
                   (unsigned)g7_ctrl_cid_fixups, (unsigned)g7_bt_hid_hold);
            for (uint32_t ci = (g7_ctrl_n > 8 ? g7_ctrl_n - 8 : 0); ci < g7_ctrl_n; ci++) {
                g7_log("ctrl[%u]: %08x sz/ret=%08x", (unsigned)ci,
                       (unsigned)g7_ctrl_ring[ci & 7][0], (unsigned)g7_ctrl_ring[ci & 7][1]);
            }
            extern volatile uint32_t g7_lk_gets, g7_lk_hits, g7_lk_puts, g7_lk_dels,
                g7_lk_zero_puts;
            extern struct { uint8_t used, id, addr[6], key[16], role; } g7_lk_tab[4];
            g7_log("lk: get=%u hit=%u put=%u del=%u zero_put=%u", (unsigned)g7_lk_gets,
                   (unsigned)g7_lk_hits, (unsigned)g7_lk_puts, (unsigned)g7_lk_dels,
                   (unsigned)g7_lk_zero_puts);
            {
                extern volatile uint32_t g7_lk_dirty, g7_lk_loaded, g7_lk_load_rc,
                    g7_lk_saves, g7_lk_save_errs;
                extern volatile int32_t g7_lk_save_last_rc;
                extern volatile uint32_t g7_eeprom_writes, g7_eeprom_write_errs,
                    g7_eeprom_write_refused, g7_iic_busy_rejects;
                g7_log("lkee: loaded=%u load_rc=%d dirty=%x saves=%u errs=%u last_rc=%d; "
                       "ee writes=%u errs=%u refused=%u busy=%u",
                       (unsigned)g7_lk_loaded, (int)g7_lk_load_rc, (unsigned)g7_lk_dirty,
                       (unsigned)g7_lk_saves, (unsigned)g7_lk_save_errs, (int)g7_lk_save_last_rc,
                       (unsigned)g7_eeprom_writes, (unsigned)g7_eeprom_write_errs,
                       (unsigned)g7_eeprom_write_refused, (unsigned)g7_iic_busy_rejects);
            }
            for (int li = 0; li < 4; li++) {
                if (g7_lk_tab[li].used) {
                    const uint8_t *a = g7_lk_tab[li].addr;
                    g7_log("lk[%d] id=%u role=%u %02x:%02x:%02x:%02x:%02x:%02x", li,
                           g7_lk_tab[li].id, g7_lk_tab[li].role,
                           a[5], a[4], a[3], a[2], a[1], a[0]);
                }
            }
            extern volatile uint32_t g7_mutex_nocreate, g7_mutex_nocreate_last;
            g7_log("mutex: uncreated pends=%u last=%08x",
                   (unsigned)g7_mutex_nocreate,
                   (unsigned)g7_mutex_nocreate_last);
            g7_log("btctrler: entered=%u pend in/out=%u/%u last=%08x; "
                   "btstack pend in/out=%u/%u last=%08x",
                   (unsigned)g7_btctrler_entered, (unsigned)g7_pend_in[0],
                   (unsigned)g7_pend_out[0], (unsigned)g7_pend_last_msg[0],
                   (unsigned)g7_pend_in[1], (unsigned)g7_pend_out[1],
                   (unsigned)g7_pend_last_msg[1]);
            uint32_t n = g7_irq_n < 16u ? g7_irq_n : 16u;
            for (uint32_t j = 0; j < n; j++) {
                g7_log("irq[%u]: idx=%u prio=%u cpu=%u fn=%08x", (unsigned)j,
                       (unsigned)(g7_irq_tab[j][0] & 0xffu),
                       (unsigned)((g7_irq_tab[j][0] >> 8) & 0xffu),
                       (unsigned)((g7_irq_tab[j][0] >> 16) & 0xffu),
                       (unsigned)g7_irq_tab[j][1]);
            }
        }
        g7_log("btq: total=%u msg=%u evt=%u cb=%u user=%u other=%u rc=%u",
               (unsigned)g7_q_total, (unsigned)g7_q_by_type[0],
               (unsigned)g7_q_by_type[1], (unsigned)g7_q_by_type[2],
               (unsigned)g7_q_by_type[3], (unsigned)g7_q_by_type[4],
               (unsigned)g7_q_last_rc);
        {
            uint32_t seq = g7_q_seq;
            uint32_t n = seq < 4u ? seq : 4u;
            for (uint32_t j = 0; j < n; j++) {
                uint32_t k = (seq - n + j) & 3u;
                g7_log("btq[%u]: %08x %08x %08x %08x", (unsigned)(seq - n + j),
                       (unsigned)g7_q_ring[k][0], (unsigned)g7_q_ring[k][1],
                       (unsigned)g7_q_ring[k][2], (unsigned)g7_q_ring[k][3]);
            }
        }
        return;
    }
    g7_log("bt: cmds: bt | btconn | hidtest <rid> | lq [reset|mon <s>]");
}

#if G7_BLE
/* ---- Bluetooth LE test build (G7_BLE=1, notes/29) -------------------------
 * The HOGP peripheral (g7_ble_hogp.c) is set up before btstack_init with
 * its own address (derived from the Classic one, so the Mac lists it as a
 * second device) and advertises only after CDC `ble start`. */
extern void le_hogp_set_icon(u16 class_type);
extern void le_hogp_set_ReportMap(u8 *map, u16 size);
extern void le_hogp_set_PNP_info(const u8 *info);
extern void bt_ble_before_start_init(void);
extern void bt_ble_init(void);
extern void ble_module_enable(u8 en);
extern int ble_hid_is_connected(void);
extern int ble_hid_data_send(u8 report_id, u8 *data, u16 len);
extern void le_hogp_disconnect(void);

const char *g7_ble_name = "G7 Pro LE";
extern volatile uint8_t g7_ble_bench;   /* app_main.c, CDC `ble bench 0|1` */
extern volatile uint8_t g7_ble_cbench;  /* app_main.c, CDC `ble cbench 0|1` */
extern volatile uint32_t g7_key_scan_count;   /* app_main.c loop counter */
static u8 g7_ble_inited, g7_ble_on;
/* Same ID as `bt id vizier`: macOS's Vizier personality reads the
 * g7_hid_desc_bt_xb layout (HYPOTHESES #45). PnP ID: source, VID, PID,
 * version, little endian. */
static const u8 g7_ble_pnp[7] = {0x01, 0x11, 0x01, 0x44, 0x14, 0x00, 0x01};

void g7_ble_before_btstack_init(void)
{
    u8 addr[6];
    lib_make_ble_address(addr, (u8 *)bt_get_mac_addr());
    le_controller_set_mac(addr);
    /* Appearance 0x03C2 = mouse (0x03C4 gamepad): HYPOTHESES #46 tests whether
     * macOS grants 11.25 ms only to mice; CDC `ble appear <hex>` changes it. */
    le_hogp_set_icon(0x03C2u);
    le_hogp_set_ReportMap((u8 *)g7_hid_desc_bt_xb, G7_HID_DESC_BT_XB_LEN);
    le_hogp_set_PNP_info(g7_ble_pnp);
    bt_ble_before_start_init();
    g7_log("ble: set up (%s), not advertising; CDC `ble start`", g7_ble_name);
}

int g7_ble_connected(void)
{
    return g7_ble_on && ble_hid_is_connected() && g7_ble_stat.encrypted;
}

static u32 g7_ble_send_ms, g7_ble_send_n;

int g7_ble_send_gamepad(const uint8_t *rpt, uint16_t len)
{
    u32 t0 = (u32)jiffies_msec();
    int rc = ble_hid_data_send(rpt[0], (u8 *)rpt + 1, (u16)(len - 1u));
    g7_ble_send_ms += (u32)jiffies_msec() - t0;
    g7_ble_send_n++;
    if (rc == 0) {
        g7_ble_stat.sent++;
    } else {
        g7_ble_stat.refused++;
    }
    return rc;
}

/* Parse up to n numbers (base 10 or 16) separated by spaces; returns the count. */
static int g7_ble_nums(const char *q, u32 *v, int n, u32 base)
{
    int k = 0;
    while (k < n) {
        while (*q == ' ') {
            q++;
        }
        u32 x = 0;
        int digits = 0;
        for (;; q++) {
            u32 d;
            if (*q >= '0' && *q <= '9') {
                d = (u32)(*q - '0');
            } else if (base == 16u && *q >= 'a' && *q <= 'f') {
                d = (u32)(*q - 'a' + 10);
            } else if (base == 16u && *q >= 'A' && *q <= 'F') {
                d = (u32)(*q - 'A' + 10);
            } else {
                break;
            }
            x = x * base + d;
            digits++;
        }
        if (!digits) {
            break;
        }
        v[k++] = x;
    }
    return k;
}

int g7_ble_console_cmd(const char *cmd)
{
    const char *a = cmd + 3;
    while (*a == ' ') {
        a++;
    }
    if (strcmp(a, "start") == 0) {
        if (!g7_bt_ready) {
            g7_log("ble: Bluetooth not started yet");
        } else if (!g7_ble_inited) {
            g7_ble_inited = 1;
            g7_ble_on = 1;
            bt_ble_init();          /* GATT profile, advertising on */
            g7_log("ble: advertising as \"%s\"", g7_ble_name);
        } else {
            g7_ble_on = 1;
            ble_module_enable(1);
            g7_log("ble: advertising again");
        }
    } else if (strncmp(a, "bench", 5) == 0) {
        g7_ble_bench = (a[5] == ' ' && a[6] == '1') ? 1u : 0u;
        g7_log("ble: bench %s (a gamepad report every tick, sequence in the last byte)",
               g7_ble_bench ? "on" : "off");
    } else if (strncmp(a, "cbench", 6) == 0) {
        g7_ble_cbench = (a[6] == ' ' && a[7] == '1') ? 1u : 0u;
        g7_log("ble: Classic bench %s (zero-motion mouse report every tick, sequence in the pad byte)",
               g7_ble_cbench ? "on" : "off");
    } else if (strncmp(a, "conn", 4) == 0 || strncmp(a, "table", 5) == 0) {
        /* ble conn|table <min> <max> <latency> <timeout>: decimal, 1.25 ms / events / 10 ms.
         * conn = request on the live link; table = first connect-time request. */
        int table = (a[0] == 't');
        u32 v[4] = {0, 0, 0, 0};
        int n = g7_ble_nums(a + (table ? 5 : 4), v, 4, 10u);
        if (n != 4) {
            g7_log("ble: usage ble conn|table <min> <max> <latency> <timeout>");
        } else if (table) {
            g7_ble_table_set((u16)v[0], (u16)v[1], (u16)v[2], (u16)v[3]);
            g7_ble_info_log();
        } else if (!ble_hid_is_connected()) {
            g7_log("ble: not connected");
        } else {
            int rc = g7_ble_conn_request((u16)v[0], (u16)v[1], (u16)v[2], (u16)v[3]);
            g7_log("ble: requesting interval %lu..%lu x 1.25 ms, latency %lu, timeout %lu x 10 ms: rc %d",
                   (unsigned long)v[0], (unsigned long)v[1], (unsigned long)v[2],
                   (unsigned long)v[3], rc);
        }
    } else if (strncmp(a, "appear", 6) == 0) {
        /* ble appear <hex>: GAP Appearance for the GATT read and the next advertising */
        u32 v = 0;
        if (g7_ble_nums(a + 6, &v, 1, 16u) == 1) {
            le_hogp_set_icon((u16)v);
        }
        g7_ble_info_log();
    } else if (strcmp(a, "stop") == 0) {
        g7_ble_on = 0;
        if (ble_hid_is_connected()) {
            le_hogp_disconnect();
        }
        ble_module_enable(0);
        g7_log("ble: off");
    } else {
        g7_log("ble: %s, %s, interval %u x 1.25 ms, latency %u, timeout %u x 10 ms",
               g7_ble_on ? "on" : "off",
               ble_hid_is_connected() ? (g7_ble_stat.encrypted ? "connected+encrypted" : "connected")
                                      : "not connected",
               (unsigned)g7_ble_stat.interval, (unsigned)g7_ble_stat.latency,
               (unsigned)g7_ble_stat.timeout);
        g7_log("ble: connects %u, drops %u, updates %u, sent %u, refused %u, bench %u/%u",
               (unsigned)g7_ble_stat.connects, (unsigned)g7_ble_stat.disconnects,
               (unsigned)g7_ble_stat.updates, (unsigned)g7_ble_stat.sent,
               (unsigned)g7_ble_stat.refused, (unsigned)g7_ble_bench, (unsigned)g7_ble_cbench);
        g7_log("ble: app loops %lu at %lu ms", (unsigned long)g7_key_scan_count,
               (unsigned long)jiffies_msec());
        {
            extern volatile uint32_t g7_loop_hist[6];
            extern u32 g7_bt_send_ms, g7_bt_send_n;
            g7_log("ble: loop work ms <1:%lu <2:%lu <4:%lu <8:%lu <16:%lu >=16:%lu",
                   (unsigned long)g7_loop_hist[0], (unsigned long)g7_loop_hist[1],
                   (unsigned long)g7_loop_hist[2], (unsigned long)g7_loop_hist[3],
                   (unsigned long)g7_loop_hist[4], (unsigned long)g7_loop_hist[5]);
            extern volatile uint32_t g7_prof_ms[8];
            g7_log("ble: ms keys %lu trig %lu stick %lu led %lu imu %lu engine %lu send %lu rest %lu",
                   (unsigned long)g7_prof_ms[0], (unsigned long)g7_prof_ms[1],
                   (unsigned long)g7_prof_ms[2], (unsigned long)g7_prof_ms[3],
                   (unsigned long)g7_prof_ms[4], (unsigned long)g7_prof_ms[5],
                   (unsigned long)g7_prof_ms[6], (unsigned long)g7_prof_ms[7]);
            g7_log("ble: send ms/calls Classic %lu/%lu LE %lu/%lu",
                   (unsigned long)g7_bt_send_ms, (unsigned long)g7_bt_send_n,
                   (unsigned long)g7_ble_send_ms, (unsigned long)g7_ble_send_n);
        }
        g7_ble_info_log();
    }
    return 1;
}
#else /* !G7_BLE: stubs for app_main.c / g7_log.c */
int g7_ble_connected(void)
{
    return 0;
}

int g7_ble_send_gamepad(const uint8_t *rpt, uint16_t len)
{
    (void)rpt;
    (void)len;
    return -1;
}

int g7_ble_console_cmd(const char *cmd)
{
    (void)cmd;
    g7_log("ble: not in this build (make G7_BLE=1)");
    return 1;
}
#endif /* G7_BLE */
