/* dg_bt.c: the G7 Pro receiver's Bluetooth: the public SDK's classic-BT HID
 * *device* library acting as the controller's host (notes/19). Derived from
 * c2-open-firmware's boards/dongle/dg_bt.c (Apache-2.0), where every odd-looking
 * choice below was found on hardware; the link protocol and SInput are gone:
 * our controller sends the same HID reports as to a PC, and they go to USB as
 * they are. Log commands: bt pair, bt forget, bt disc, bt connect AA:..,
 * bt hid, stats [on|off]. */
#include "system/app_core.h"
#include "system/includes.h"
#include "app_config.h"
#include "btcontroller_config.h"
#include "btstack/avctp_user.h"
#include "btstack/btstack_task.h"
#include "bt_common.h"
#include "edr_hid_user.h"
#include "app_comm_bt.h"

#ifdef CONFIG_DONGLE_FW

#include <string.h>
#include "dongle.h"
#include "gp_log.h"

extern void bt_set_local_name(char *name, u8 len);
extern void bt_pll_para(u32 osc, u32 sys, u8 low_power, u8 xosc);
extern void bt_set_mac_addr(u8 *addr);
extern int hid_diy_set_sendbuf_size(u16 size);
extern unsigned long jiffies_msec(void);
extern void get_random_number(u8 *ptr, u8 len);                    /* system/user_cfg.h */
#ifndef BTSTACK_EVENT_HCI_CONNECTIONS_DELETE
#define BTSTACK_EVENT_HCI_CONNECTIONS_DELETE 0x6D                   /* btstack/bluetooth.h */
#endif

/* The library wants a HID descriptor for its own (device) record; the
 * receiver never sends on it. A one-byte vendor input report. */
static const u8 dg_bt_report_desc[] = {
    0x06, 0x00, 0xFF, 0x09, 0x01, 0xA1, 0x01,
    0x85, 0x01, 0x15, 0x00, 0x26, 0xFF, 0x00, 0x75, 0x08, 0x95, 0x01, 0x09, 0x01, 0x81, 0x02,
    0xC0,
};

static const edr_sniff_par_t dg_sniff_param = {
    .sniff_mode = SNIFF_MODE_ANCHOR,
    .cnt_time = 1,
    .max_interval_slots = 16,
    .min_interval_slots = 16,
    .attempt_slots = 2,
    .timeout_slots = 1,
    .check_timer_period = 200,
};

static edr_init_cfg_t dg_edr_config = {
    .page_timeout = 8000,
    .super_timeout = 1000,                   /* ms: a lost controller is noticed in ~1 s (was 8 s; notes/16) */
    .io_capabilities = 3,                    /* NoInputNoOutput: just-works pairing */
    .passkey_enable = 0,
    .authentication_req = 2,
    .oob_data = 0,
    .sniff_param = &dg_sniff_param,
    .class_type = BD_CLASS_GAMEPAD,
    .report_map = dg_bt_report_desc,
    .report_map_size = sizeof(dg_bt_report_desc),
};

/* ---- What arrives on the HID channels ------------------------------------ */
static volatile u32 dg_rx_count, dg_rx_bytes;

static volatile u8 dg_hid;                  /* HID channels up (reports arriving); see below */

static void dg_bt_hid_in(u8 *packet, u16 size, u16 channel)
{
    if (size >= 2 && packet[0] == 0xa1) {    /* HIDP DATA | INPUT, then the report ID */
        dg_usb_report(packet + 1, size - 1);
        dg_hid = 1;
    }
    dg_rx_count++;
    dg_rx_bytes += size;
    if (dg_rx_count <= 3) {                  /* the first packets (up to 24 B) */
        char hex[24 * 3 + 1];
        int n = size < 24 ? size : 24;
        for (int i = 0; i < n; i++) {
            snprintf(hex + i * 3, 4, "%02x ", packet[i]);
        }
        hex[n * 3] = 0;
        gp_log("bt rx #%u ch %04x len %u: %s", (unsigned)dg_rx_count, channel, size, hex);
    }
}

/* Once a second: the last second's rates, on `stats` (once), `stats on`, else
 * once a minute while reports flow. */
static u8 dg_stats_once, dg_stats_on;

static void dg_bt_rx_report(void *priv)
{
    static u32 count0, sent0, repl0, flush0;
    static u8 secs;
    u32 c = dg_rx_count, sent = dg_usb_sent, repl = dg_usb_replaced, flush = dg_usb_flushed;
    u32 n, sum, max;
    OS_ENTER_CRITICAL();
    n = dg_wait_n;
    sum = dg_wait_sum;
    max = dg_wait_max;
    dg_wait_n = dg_wait_sum = dg_wait_max = 0;
    OS_EXIT_CRITICAL();
    if (dg_stats_on || dg_stats_once || (c != count0 && ++secs >= 60)) {
        secs = 0;
        dg_stats_once = 0;
        gp_log("stats: bt rx %u/s, usb out %u/s, replaced %u, flushed %u, bt->usb avg %u max %u us",
               (unsigned)(c - count0), (unsigned)(sent - sent0), (unsigned)(repl - repl0),
               (unsigned)(flush - flush0), (unsigned)(n ? sum / n : 0), (unsigned)max);
    }
    count0 = c;
    sent0 = sent;
    repl0 = repl;
    flush0 = flush;
}

/* ---- Host -> controller: output reports ----------------------------------
 * From USB (SET_REPORT on EP0, inside the USB interrupt): only copied here,
 * newest wins (rumble is a state), and sent from the app task within 2 ms as
 * a HIDP DATA|OUTPUT (0xa2) packet; the controller's g7_bt_hid_output strips
 * the header (impl/g7pro-fw notes/23). Not connected: dropped (counted).
 * From c2-open-firmware's dg_bt_output (Apache-2.0). */
extern int edr_hid_data_send_ext(u8 report_type, u8 report_id, u8 *data, u16 len);
#define DG_OUT_MAX          16
static u8 dg_out[DG_OUT_MAX];
static volatile u8 dg_out_len;              /* 0: nothing waiting; else id + data */
static volatile u32 dg_out_sent, dg_out_lost, dg_out_drop, dg_out_fail;

void dg_bt_output(u8 id, const u8 *data, u16 len)
{
    if (len > DG_OUT_MAX - 1) {
        len = DG_OUT_MAX - 1;
    }
    OS_ENTER_CRITICAL();
    if (dg_out_len) {
        dg_out_lost++;                      /* replaced before it went out */
    }
    dg_out[0] = id;
    memcpy(dg_out + 1, data, len);
    dg_out_len = len + 1;
    OS_EXIT_CRITICAL();
}

static void dg_bt_output_poll(void *priv)
{
    u8 buf[DG_OUT_MAX];
    u8 n;
    if (!dg_out_len) {
        return;
    }
    OS_ENTER_CRITICAL();
    n = dg_out_len;
    memcpy(buf, dg_out, n);
    dg_out_len = 0;
    OS_EXIT_CRITICAL();
    if (!dg_hid) {
        dg_out_drop++;
        return;
    }
    int ret = edr_hid_data_send_ext(0xa2, buf[0], buf + 1, n - 1);
    if (ret) {
        dg_out_fail++;
        gp_log("bt: output report %02x not sent (%d)", buf[0], ret);
    } else if (++dg_out_sent <= 3) {
        gp_log("bt: output report %02x sent, %u bytes", buf[0], (unsigned)(n - 1));
    }
}

void dg_bt_output_dump(void)
{
    gp_log("bt out: sent %u, replaced %u, dropped (not connected) %u, failed %u",
           (unsigned)dg_out_sent, (unsigned)dg_out_lost, (unsigned)dg_out_drop, (unsigned)dg_out_fail);
}

/* ---- Reconnection and pairing --------------------------------------------
 * Reconnection is the controller's job: the receiver stays connectable and
 * never pages (C2: reconnects the receiver started failed authentication),
 * not even after a Connection Timeout, where the SDK's handler would (its
 * page collided with the controller's; notes/21).
 * Pairing: drop the link, search ~10 s, take the first device named as our
 * controller, forget the old pairing, connect. There is no button, so a
 * receiver that has never been paired searches by itself, again and again; once
 * paired it only does so on `bt pair` or after `bt forget`, so it never
 * grabs a controller that is being paired with something else. */
#define DG_PAD_NAME         "GameSir G7 Pro"
#define DG_SEARCH_GAP_MS    3000            /* unpaired: pause between searches */
#define DG_BOND_ID          50              /* syscfg user id: 0xB0, the paired controller's address */
#define DG_BOND_MAGIC       0xB0
static u8 dg_bonded;
static volatile u8 dg_bond_new;             /* the address in dg_found_addr is being paired */
static void dg_bt_log_addr(const char *what, const u8 *a);

/* Connectable (a pad on its receiver link pages us at its start-up) but not
 * discoverable: nothing needs to find the receiver, it searches itself
 * (it showed up as "C2 receiver" in the PC's Bluetooth list). */
static void dg_bt_connectable(void)
{
    bt_wait_phone_connect_control(1);
    user_send_cmd_prepare(USER_CTRL_WRITE_SCAN_DISABLE, 0, NULL);
}

/* A page that never ends (pairing's connect, `bt connect`). After a Connection Timeout (0x08) the SDK's
 * handler paged again at once and the library then sat "paging" with no
 * result: no page, no page scan (the pad's own page unanswered), our
 * retries ignored, until a restart (2026-11-14). Failed connections are
 * ours now (dg_bt_event), and a page with no Connection Complete within
 * DG_PAGE_STUCK_MS (page timeout 8000 slots = 5 s) is cancelled; after
 * DG_PAGE_STUCK_MAX of those in a row the receiver restarts. */
#define DG_PAGE_STUCK_MS    15000
#define DG_PAGE_STUCK_MAX   3
static volatile u32 dg_page_since;          /* jiffies_msec of the outstanding page | 1, 0: none */
static u8 dg_page_stuck;                    /* stuck pages in a row */

static void dg_bt_restart(void *priv)
{
    cpu_reset();
}

static void dg_bt_paging(void)
{
    dg_page_since = jiffies_msec() | 1;
}
#define DG_INQUIRY_LEN      8               /* x 1.28 s */
#define DG_PAIR_TIMEOUT_MS  15000           /* pairing ends by itself, whatever the library says */

extern void inquiry_result_handle_register(void (*handle)(char *name, u8 name_len, u8 *addr, u32 dev_class, char rssi));

static volatile u8 dg_acl;                  /* ACL link up */
static volatile u8 dg_hid;                  /* HID channels up (reports arriving) */
static volatile u8 dg_pairing;
static u8 dg_bt_up;                         /* the stack is up */
static volatile u8 dg_found;                /* pairing: a pad found, dg_found_addr */
static u8 dg_found_addr[6];

u8 dg_bt_state(void)
{
    return dg_pairing ? DG_BT_PAIRING : (dg_acl && dg_hid) ? DG_BT_CONNECTED : DG_BT_IDLE;
}

static void dg_bt_inquiry_result(char *name, u8 name_len, u8 *addr, u32 dev_class, char rssi)
{
    char n[33];
    int l = name_len < 32 ? name_len : 32;
    memcpy(n, name ? name : "", name ? l : 0);
    n[name ? l : 0] = 0;
    gp_log("bt: found %02X:%02X:%02X:%02X:%02X:%02X class %06x rssi %d \"%s\"",
           addr[5], addr[4], addr[3], addr[2], addr[1], addr[0], (unsigned)dev_class, rssi, n);
    if (dg_pairing && !dg_found && !strncmp(n, DG_PAD_NAME, sizeof(DG_PAD_NAME) - 1)) {
        memcpy(dg_found_addr, addr, 6);
        dg_found = 1;
    }
}

void dg_bt_pair_start(void)
{
    if (dg_pairing) {
        return;
    }
    gp_log("bt: pairing: searching ~%u s for \"%s\"", DG_INQUIRY_LEN * 128 / 100, DG_PAD_NAME);
    dg_pairing = 1;
    dg_found = 0;
    if (dg_acl) {
        user_send_cmd_prepare(USER_CTRL_DISCONNECTION_HCI, 0, NULL);
    }
    user_send_cmd_prepare(USER_CTRL_WRITE_SCAN_DISABLE, 0, NULL);
    user_send_cmd_prepare(USER_CTRL_WRITE_CONN_DISABLE, 0, NULL);
    u8 len = DG_INQUIRY_LEN;
    int ret = user_send_cmd_prepare(USER_CTRL_SEARCH_DEVICE, 1, &len);
    if (ret) {
        gp_log("bt: pairing: the search was refused (%d)", ret);
    }
}

static void dg_bt_pair_end(const char *why)
{
    gp_log("bt: pairing: %s", why);
    dg_pairing = 0;
    if (!dg_acl) {
        dg_bt_connectable();
    }
}

/* App task, every 100 ms: pairing's next step, and a page that never ends. */
static void dg_bt_bond_save(void)
{
    u8 r[7] = { DG_BOND_MAGIC };
    memcpy(r + 1, dg_found_addr, 6);
    int n = syscfg_write(DG_BOND_ID, r, sizeof(r));
    dg_bonded = 1;
    dg_bt_log_addr(n == sizeof(r) ? "bt: paired with" : "bt: paired (NOT SAVED) with", dg_found_addr);
}

static void dg_bt_forget(void)
{
    u8 r[7] = {0};
    syscfg_write(DG_BOND_ID, r, sizeof(r));
    dg_bonded = 0;
    dg_bond_new = 0;
    dg_lk_forget();
    user_send_cmd_prepare(USER_CTRL_DEL_ALL_REMOTE_INFO, 0, NULL);
    if (dg_acl) {
        user_send_cmd_prepare(USER_CTRL_DISCONNECTION_HCI, 0, NULL);
    }
}

static void dg_bt_poll(void *priv)
{
    static u16 pair_ms, gap_ms;
    if (dg_bond_new && dg_acl && dg_hid) {
        dg_bond_new = 0;
        dg_bt_bond_save();
        dg_lk_save(dg_found_addr);
    }
#if defined(DG_TEST_RESET_S) || defined(DG_NO_SEARCH)
    /* Test builds never search by themselves: they run unattended and could
     * take a controller somebody is using. (`bt pair` still does.) */
    int search = 0;
#else
    int search = 1;
#endif
    if (!search || dg_bonded || dg_pairing || dg_acl || dg_page_since || !dg_bt_up) {
        gap_ms = 0;
    } else if ((gap_ms += 100) >= DG_SEARCH_GAP_MS) {
        gap_ms = 0;
        dg_bt_pair_start();
    }
    if (!dg_pairing) {
        pair_ms = 0;
    } else if ((pair_ms += 100) >= DG_PAIR_TIMEOUT_MS) {
        user_send_cmd_prepare(USER_CTRL_INQUIRY_CANCEL, 0, NULL);
        dg_bt_pair_end("timed out");
        return;
    }
    if (dg_pairing && dg_found) {
        dg_found = 0;
        user_send_cmd_prepare(USER_CTRL_INQUIRY_CANCEL, 0, NULL);
        user_send_cmd_prepare(USER_CTRL_DEL_ALL_REMOTE_INFO, 0, NULL);   /* the new pad replaces the old */
        dg_bt_log_addr("bt: pairing: connecting to", dg_found_addr);
        user_send_cmd_prepare(USER_CTRL_START_CONNEC_VIA_ADDR, 6, dg_found_addr);
        dg_bt_paging();
        dg_bond_new = 1;
        dg_bt_pair_end("controller found");
        return;
    }
    if (dg_acl) {
        dg_page_since = 0;
        dg_page_stuck = 0;
    }
    if (dg_pairing || dg_acl) {
        return;
    }
    u32 since = dg_page_since;
    if (since) {
        if (jiffies_msec() - since < DG_PAGE_STUCK_MS) {
            return;                                  /* a page is out: its result first */
        }
        dg_page_since = 0;
        if (++dg_page_stuck >= DG_PAGE_STUCK_MAX) {
            gp_log("bt: %u pages in a row never ended: restarting the receiver", dg_page_stuck);
            sys_timeout_add(NULL, dg_bt_restart, 300);   /* the log line goes out first */
            dg_page_since = jiffies_msec() | 1;          /* nothing more meanwhile */
            return;
        }
        gp_log("bt: the page never ended (%u s): cancelling it, connectable again", DG_PAGE_STUCK_MS / 1000);
        user_send_cmd_prepare(USER_CTRL_PAGE_CANCEL, 0, NULL);
        dg_bt_connectable();
    }
}

/* ---- Start-up and events ------------------------------------------------- */
/* The receiver's own address. The one in its configuration (BTIF) is not
 * its own: two receivers both had <receiver-bt-addr> (2026-11-24), so a pad
 * paging its receiver could reach the other one, fail authentication
 * ("PIN or Key Missing"), and its library then forgot the pairing: the pad
 * never came back. So each receiver makes one up the first time it starts
 * (the configured address's company part, a random device part) and keeps
 * it in DG_ADDR_ID. Library order: least significant byte first, so bytes
 * 0..2 are the LAP; 0x9E8B00..0x9E8B3F are reserved (inquiry access codes). */
#define DG_ADDR_ID          48                  /* syscfg user id (apps/hid uses up to 47) */
#define DG_ADDR_MAGIC       0xAD

static void dg_bt_own_addr(void)
{
    u8 r[7];
    if (syscfg_read(DG_ADDR_ID, r, sizeof(r)) == sizeof(r) && r[0] == DG_ADDR_MAGIC) {
        bt_set_mac_addr(r + 1);
        return;
    }
    const u8 *cfg = bt_get_mac_addr();
    int ff = 1, zero = 1;
    for (int i = 0; i < 6; i++) {
        ff &= cfg[i] == 0xff;
        zero &= cfg[i] == 0x00;
    }
    static const u8 nap_uap[3] = {0x0D, 0xC7, 0x02};    /* none configured: 02:C7:0D (locally administered) */
    memcpy(r + 4, ff || zero ? nap_uap : cfg + 3, 3);
    u32 lap;
    do {
        get_random_number(r + 1, 3);
        r[1] ^= (u8)jiffies_msec();
        lap = r[1] | r[2] << 8 | (u32)r[3] << 16;
    } while (lap >= 0x9E8B00 && lap <= 0x9E8B3F);
    r[0] = DG_ADDR_MAGIC;
    syscfg_write(DG_ADDR_ID, r, sizeof(r));
    bt_set_mac_addr(r + 1);
    gp_log("bt: made this receiver's own address (pads paired before must pair again)");
}

void dg_bt_init(void)
{
    const char *name = GP_PRODUCT_NAME;
    u8 bond[7];
    dg_bt_own_addr();
    dg_bonded = syscfg_read(DG_BOND_ID, bond, sizeof(bond)) == sizeof(bond) && bond[0] == DG_BOND_MAGIC;
    clk_set("sys", BT_NORMAL_HZ);
    bt_pll_para(TCFG_CLOCK_OSC_HZ, clk_get("sys"), 0, 0);
    btstack_edr_start_before_init(&dg_edr_config, 0);
    user_hid_init(dg_bt_hid_in);
    bt_set_local_name((char *)name, strlen(name));
    inquiry_result_handle_register(dg_bt_inquiry_result);
    btstack_init();
    sys_timer_add(NULL, dg_bt_rx_report, 1000);
    sys_timer_add(NULL, dg_bt_poll, 100);
    sys_timer_add(NULL, dg_bt_output_poll, 2);   /* host -> controller: at most 2 ms late */
    gp_log("bt: stack starting as \"%s\", %s", name, dg_bonded ? "paired" : "not paired");
}

static void dg_bt_log_addr(const char *what, const u8 *a)
{
    /* The library keeps addresses least significant byte first; Linux
     * writes them most significant first. Both shown. */
    gp_log("%s %02X:%02X:%02X:%02X:%02X:%02X (library order %02x %02x %02x %02x %02x %02x)", what,
           a[5], a[4], a[3], a[2], a[1], a[0], a[0], a[1], a[2], a[3], a[4], a[5]);
}

int dg_bt_event(struct sys_event *e)
{
    if (e->type != SYS_BT_EVENT) {
        return 0;
    }
    struct bt_event *bt = &e->u.bt;
    if ((u32)e->arg == SYS_BT_EVENT_TYPE_CON_STATUS) {
        gp_log("bt: status event %d value %d", bt->event, bt->value);
        if (bt->event == BT_STATUS_INIT_OK) {
            dg_bt_log_addr("bt: init ok, own address", bt_get_mac_addr());
            hid_diy_set_sendbuf_size(2 + 64);
            btstack_edr_start_after_init(0);
            /* Role switch stays allowed: the controller asks to become slave
             * on every link (+0.23 s), and refused (0x21) its library never
             * finished authentication; the link stalled for 10 s (notes/21). */
            u8 bond[7];
            if (dg_bonded && syscfg_read(DG_BOND_ID, bond, sizeof(bond)) == sizeof(bond)) {
                dg_lk_restore(bond + 1);
            }
            dg_bt_up = 1;
            gp_log("bt: connectable");
            dg_bt_connectable();
            dg_crumb(9);
            return 1;
        }
        if (bt->event == BT_STATUS_INQUIRY_TIMEOUT && dg_pairing) {
            dg_bt_pair_end("no controller found");
        }
        bt_comm_edr_status_event_handler(bt);
    } else if ((u32)e->arg == SYS_BT_EVENT_TYPE_HCI_STATUS) {
        gp_log("bt: hci event %02x value %02x", bt->event, bt->value);
        int failed = bt->event == HCI_EVENT_CONNECTION_COMPLETE && bt->value != ERROR_CODE_SUCCESS;
        if (bt->event == HCI_EVENT_CONNECTION_COMPLETE) {
            dg_page_since = 0;                   /* the page (or the pad's) has its result */
            if (!failed) {
                dg_page_stuck = 0;
            }
        }
        if (bt->event == HCI_EVENT_CONNECTION_COMPLETE && bt->value == ERROR_CODE_SUCCESS) {
            dg_acl = 1;
        } else if (bt->event == HCI_EVENT_DISCONNECTION_COMPLETE || failed) {
            dg_acl = 0;
            dg_hid = 0;
            dg_usb_neutral();                    /* nothing stays held down on the PC */
        }
        if (failed) {
            dg_bond_new = 0;
            /* Not the SDK's handler: it pages again at once on a Connection
             * Timeout (that page never ended, see DG_PAGE_STUCK_MS) and makes
             * us discoverable on a page timeout. Connectable: the pad pages
             * us. */
            if (!dg_pairing) {
                dg_bt_connectable();
            }
            return 1;
        }
        if (bt->event == BTSTACK_EVENT_HCI_CONNECTIONS_DELETE) {
            /* A link's end (value = reason), before its Disconnection
             * Complete. Not the SDK's handler: on a Connection Timeout it
             * pages the controller at once. */
            return 1;
        }
        bt_comm_edr_hci_event_handler(bt);
        if (bt->event == HCI_EVENT_DISCONNECTION_COMPLETE && !dg_pairing) {
            user_send_cmd_prepare(USER_CTRL_WRITE_SCAN_DISABLE, 0, NULL);   /* the SDK's handler made us discoverable */
        }
    }
    return 1;
}

/* ---- Debug-log commands ("bt ...") --------------------------------------- */
static int dg_hex(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 :
           c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* "AA:BB:CC:DD:EE:FF" (Linux order) -> the library's order (no sscanf here). */
static int dg_parse_addr(const char *s, u8 out[6])
{
    for (int i = 0; i < 6; i++) {
        int hi = dg_hex(s[0]), lo = dg_hex(s[1]);
        if (hi < 0 || lo < 0 || (i < 5 && s[2] != ':')) {
            return 0;
        }
        out[5 - i] = hi << 4 | lo;
        s += 3;
    }
    return 1;
}

int dg_bt_command(const char *cmd)
{
    if (!strncmp(cmd, "bt connect ", 11)) {
        static u8 addr[6];
        if (!dg_parse_addr(cmd + 11, addr)) {
            gp_log("cmd: bt connect AA:BB:CC:DD:EE:FF (as Linux writes it)");
            return 1;
        }
        dg_bt_log_addr("cmd: paging", addr);
        user_send_cmd_prepare(USER_CTRL_START_CONNEC_VIA_ADDR, 6, addr);
        dg_bt_paging();
        return 1;
    }
    if (!strcmp(cmd, "bt hid")) {
        gp_log("cmd: asking for the HID channels");
        user_send_cmd_prepare(USER_CTRL_HID_CONN, 0, NULL);
        return 1;
    }
    if (!strcmp(cmd, "bt pair")) {
        dg_bt_pair_start();
        return 1;
    }
    if (!strcmp(cmd, "bt forget")) {
        gp_log("cmd: forgetting the paired controller");
        dg_bt_forget();
        return 1;
    }
    if (!strcmp(cmd, "stats")) {
        dg_stats_once = 1;
        dg_bt_output_dump();
        return 1;
    }
    if (!strcmp(cmd, "stats on") || !strcmp(cmd, "stats off")) {
        dg_stats_on = cmd[7] == 'n';
        gp_log("cmd: stats every second %s", dg_stats_on ? "on" : "off");
        return 1;
    }
    if (!strcmp(cmd, "bt disc")) {
        gp_log("cmd: disconnecting");
        user_send_cmd_prepare(USER_CTRL_DISCONNECTION_HCI, 0, NULL);
        return 1;
    }
    return 0;
}

#endif
