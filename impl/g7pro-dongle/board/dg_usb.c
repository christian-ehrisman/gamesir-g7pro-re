/* dg_usb.c: the G7 Pro receiver's USB device: the debug log (CDC) and the
 * controller's reports.
 *  - Default (XInput, 3537:01AE): interface 0 is a wired Xbox 360 pad's
 *    (class FF/5D/01, stock's bytes, as c2-open-firmware's gp_xinput_desc.c)
 *    with the Microsoft OS descriptors (string 0xEE, compat ID "XUSB10") that
 *    make Windows bind its built-in Xbox 360 driver: games see an XInput pad.
 *    The controller's gamepad report (ID 1) is turned into the 20-byte XInput
 *    state; XInput rumble goes back to the controller. Interface 1 is HID with
 *    the unified descriptor minus its gamepad collection (mouse 9, keyboard 3,
 *    consumer 2), so there is one gamepad, not two.
 *  - Built with DG_HID_GAMEPAD (3537:01AC): one HID interface with the whole
 *    unified descriptor (mouse 9, gamepad 1, keyboard 3, consumer 2;
 *    impl/g7pro-fw g7_hid.c, the same bytes it uses on its cable and over
 *    Bluetooth). macOS has no Xbox 360 driver: use this build there.
 * Either way a vendor collection follows whose output report `0F 17 55 88`
 * enters the USB bootloader. Always the same device, controller connected or
 * not: nothing re-enumerates.
 * Endpoint handling derived from c2-open-firmware's dg_usb.c (Apache-2.0). */
#include "system/includes.h"
#include "app_config.h"
#include "usb/device/usb_stack.h"
#include "usb/device/hid.h"
#include "usb/device/cdc.h"
#include "usb/device/descriptor.h"
#include "usb_config.h"

#ifdef CONFIG_DONGLE_FW

#include <string.h>
#include "dongle.h"
#include "gp_log.h"
#include "g7_hid.h"

#define DG_VID              0x3537
#ifdef DG_HID_GAMEPAD
#define DG_XINPUT           0
#define DG_PID              0x01AC          /* the controller's custom firmware is 01AB on its cable */
#else
#define DG_XINPUT           1
#define DG_PID              0x01AE          /* new ID: Windows caches the OS descriptor answer per ID */
#endif
#define DG_BCD              0x0100
#define DG_HID_MAXP         64
#define DG_HID_EP           (DG_XINPUT ? 1 : HID_EP_IN)   /* XInput takes EP 2, as stock's */

/* The unified descriptor's gamepad collection (impl/g7pro-fw g7_hid.c, host
 * test test_hid checks the bounds): left out in XInput mode. */
#define DG_PAD_COL_AT       74u
#define DG_PAD_COL_LEN      80u

#if DG_XINPUT
#define DG_XI_EP            2               /* IN 0x82, OUT 0x02, as stock */
#define DG_XI_MAXP          32
#define DG_XI_LEN           20
#define DG_MS_OS_INDEX      0xEE
#define DG_MS_VENDOR_CODE   0x90            /* as stock's "MSFT100" string */

static const u8 dg_xi_itf_desc[] = {
    USB_DT_INTERFACE_SIZE, USB_DT_INTERFACE,
    0x00,                                   /* bInterfaceNumber: set in hid_desc_config */
    0x00, 0x02, 0xff, 0x5d, 0x01, 0x00,     /* 2 endpoints, vendor: XInput gamepad */
    /* the XInput class descriptor (undocumented: its endpoints and report
     * sizes), byte for byte stock's 16-byte form */
    0x10, 0x21, 0x10, 0x01, 0x01, 0x24,
    USB_DIR_IN | DG_XI_EP, 0x14, 0x03, 0x00, 0x03, 0x13,
    DG_XI_EP, 0x00, 0x03, 0x00,
    USB_DT_ENDPOINT_SIZE, USB_DT_ENDPOINT,
    USB_DIR_IN | DG_XI_EP, USB_ENDPOINT_XFER_INT, LOBYTE(DG_XI_MAXP), HIBYTE(DG_XI_MAXP),
    0x01,                                   /* 1 ms, as stock */
    USB_DT_ENDPOINT_SIZE, USB_DT_ENDPOINT,
    DG_XI_EP, USB_ENDPOINT_XFER_INT, LOBYTE(DG_XI_MAXP), HIBYTE(DG_XI_MAXP),
    0x08,
};
static const u8 dg_ms_os_string[] = {
    0x12, USB_DT_STRING, 'M', 0, 'S', 0, 'F', 0, 'T', 0, '1', 0, '0', 0, '0', 0, DG_MS_VENDOR_CODE, 0x00,
};
static u8 dg_ms_compat_id[] = {
    0x28, 0x00, 0x00, 0x00,                 /* dwLength 40 */
    0x00, 0x01,                             /* bcdVersion 1.00 */
    0x04, 0x00,                             /* wIndex: extended compat ID */
    0x01,                                   /* one function */
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00,                                   /* the XInput interface: set in hid_desc_config */
    0x01,
    'X', 'U', 'S', 'B', '1', '0', 0x00, 0x00,            /* compatible ID */
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,      /* sub-compatible ID */
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};
#define DG_MS_COMPAT_ITF_AT 16
#endif

static const u8 dg_vendor_desc[] = {
    0x06, 0xF0, 0xFF,                       /* usage page 0xFFF0 */
    0x09, 0x40,
    0xA1, 0x01,
    0x15, 0x00, 0x26, 0xFF, 0x00,           /*   logical 0..255 */
    0x35, 0x00, 0x45, 0x00, 0x65, 0x00,     /*   no physical range or unit left over */
    0x75, 0x08,
    0x85, 0x0F, 0x09, 0x22, 0x95, 0x3F, 0x91, 0x02,   /* output report 0x0F, 63 bytes */
    0xC0,
};
#define DG_REPORT_DESC_LEN  (G7_HID_DESC_UNIFIED_LEN - (DG_XINPUT ? DG_PAD_COL_LEN : 0) + sizeof(dg_vendor_desc))
static u8 dg_report_desc[DG_REPORT_DESC_LEN];

static const u8 dg_itf_desc[] = {
    USB_DT_INTERFACE_SIZE, USB_DT_INTERFACE,
    0x00,                                   /* bInterfaceNumber: set in hid_desc_config */
    0x00, 0x01, USB_CLASS_HID, 0x00, 0x00, 0x00,
    0x09, USB_HID_DT_HID, 0x11, 0x01, 0x00, 0x01, 0x22,
    LOBYTE(DG_REPORT_DESC_LEN), HIBYTE(DG_REPORT_DESC_LEN),
    USB_DT_ENDPOINT_SIZE, USB_DT_ENDPOINT,
    USB_DIR_IN | DG_HID_EP, USB_ENDPOINT_XFER_INT,
    LOBYTE(DG_HID_MAXP), HIBYTE(DG_HID_MAXP),
    0x01,                                   /* 1 ms */
};

static volatile s8 dg_usb_id = -1;
static volatile u8 dg_usb_ready;            /* the host fetched the report descriptor */
static u32 dg_ready_us;
static volatile u32 dg_dev_desc_n, dg_bus_reset_n;
static u8 *dg_ep_in_dma;

/* ---- Reports to the host -------------------------------------------------------
 * The gamepad report is a state: newest wins. Keyboard, consumer and mouse
 * reports are events (a press and its release, movement), kept in order in a
 * queue. When both wait they alternate. One writer at a time: everything here
 * runs with interrupts off. */
#define DG_REP_MAX          G7_HID_KEYBOARD_RPT_LEN
#define DG_QUEUE            16              /* power of two */
struct dg_rep { u8 len; u8 d[DG_REP_MAX]; };
static struct dg_rep dg_pad, dg_q[DG_QUEUE], dg_last_kbd, dg_last_cons;
static u8 dg_q_head, dg_q_tail, dg_pad_wait, dg_turn;
static u32 dg_pad_t;                        /* when the gamepad slot was filled */
static u32 dg_full_since;                   /* the IN endpoint has held a packet since (dg_us), 0: free */
static u8 dg_flush_run;
volatile u32 dg_usb_sent, dg_usb_replaced, dg_usb_flushed, dg_usb_refused, dg_usb_qdrop;
volatile u32 dg_wait_n, dg_wait_sum, dg_wait_max;

#define DG_READY_US         100000          /* quiet after the descriptor fetch (C2: early writes stuck the endpoint) */
#define DG_IN_STALE_US      50000           /* uncollected for this long: flushed */

static void dg_ep_setup(usb_dev id)
{
    usb_g_ep_config(id, DG_HID_EP | USB_DIR_IN, USB_ENDPOINT_XFER_INT, 0, dg_ep_in_dma, DG_HID_MAXP);
    usb_enable_ep(id, DG_HID_EP);
}

#if DG_XINPUT
/* ---- XInput: the gamepad on its own endpoint ------------------------------------
 * State: 00 14, buttons (u16: d-pad up down left right, start, back, L3, R3,
 * LB, RB, guide, -, A, B, X, Y), LT, RT, LX LY RX RY (s16, +Y up), 6 zero.
 * Newest wins; sent once the host has configured the device (no HID
 * descriptor fetch to wait for here). Interrupts off, as the HID side. */
static u8 dg_xi[DG_XI_LEN] = { 0x00, DG_XI_LEN };   /* neutral until the controller's first report */
static u8 dg_xi_wait, dg_xi_ready, dg_xi_up_log;
static u32 dg_xi_ready_us;
static u8 *dg_xi_in_dma, *dg_xi_out_dma;
volatile u32 dg_xi_sent, dg_xi_replaced, dg_xi_rumble;

static void dg_xi_rx(struct usb_device_t *usb_device, u32 ep);

static void dg_xi_ep_setup(usb_dev id)
{
    usb_g_ep_config(id, DG_XI_EP | USB_DIR_IN, USB_ENDPOINT_XFER_INT, 0, dg_xi_in_dma, DG_XI_MAXP);
    usb_g_ep_config(id, DG_XI_EP | USB_DIR_OUT, USB_ENDPOINT_XFER_INT, 1, dg_xi_out_dma, DG_XI_MAXP);
    usb_g_set_intr_hander(id, DG_XI_EP | USB_DIR_OUT, dg_xi_rx);
    usb_enable_ep(id, DG_XI_EP);
}

/* HID axis 1..255, centre 128 -> -32767..32767 */
static s16 dg_xi_axis(u8 v)
{
    int d = (int)v - 128;
    if (d < -127) {
        d = -127;
    }
    return (s16)(d * 32767 / 127);
}

static void dg_xi_put16(u8 *p, int v)
{
    p[0] = (u8)v;
    p[1] = (u8)(v >> 8);
}

/* The controller's report 1 (g7_hid_gamepad_report: 17 buttons, hat, X Y Z
 * Rz Rx Ry as 8 bits, Y down) -> the XInput state. Share, the back paddles
 * and M have no XInput button: bind them to one in the workbench. */
static void dg_xi_encode(const u8 *rep)
{
    static const u8 map[][2] = {             /* HID button n -> XInput bit */
        { G7_HID_BTN_A, 12 }, { G7_HID_BTN_B, 13 }, { G7_HID_BTN_X, 14 }, { G7_HID_BTN_Y, 15 },
        { G7_HID_BTN_LB, 8 }, { G7_HID_BTN_RB, 9 }, { G7_HID_BTN_VIEW, 5 }, { G7_HID_BTN_MENU, 4 },
        { G7_HID_BTN_LS, 6 }, { G7_HID_BTN_RS, 7 }, { G7_HID_BTN_HOME, 10 },
    };
    static const u8 hat_bits[8] = { 1, 1 | 8, 8, 2 | 8, 2, 2 | 4, 4, 1 | 4 };   /* up 1, down 2, left 4, right 8 */
    u32 hb = rep[1] | (u32)rep[2] << 8 | (u32)rep[3] << 16;
    u16 b = 0;
    for (int i = 0; i < ARRAY_SIZE(map); i++) {
        if (hb & (1u << (map[i][0] - 1))) {
            b |= 1u << map[i][1];
        }
    }
    u8 hat = rep[4] & 0x0F;
    if (hat < 8) {
        b |= hat_bits[hat];
    }
    memset(dg_xi, 0, sizeof(dg_xi));
    dg_xi[1] = DG_XI_LEN;
    dg_xi_put16(&dg_xi[2], b);
    dg_xi[4] = rep[7];                      /* Z: LT */
    dg_xi[5] = rep[8];                      /* Rz: RT */
    dg_xi_put16(&dg_xi[6], dg_xi_axis(rep[5]));
    dg_xi_put16(&dg_xi[8], -dg_xi_axis(rep[6]));
    dg_xi_put16(&dg_xi[10], dg_xi_axis(rep[9]));
    dg_xi_put16(&dg_xi[12], -dg_xi_axis(rep[10]));
}

static void dg_xi_try_send(void)
{
    if (dg_usb_id < 0) {
        return;
    }
    struct usb_device_t *dev = usb_id2device(dg_usb_id);
    int configured = dev && dev->bDeviceStates == USB_CONFIGURED;
    if (configured && !dg_xi_ready) {
        dg_xi_ep_setup(dg_usb_id);
        dg_xi_ready_us = dg_us();
        dg_xi_ready = 1;
        dg_xi_wait = 1;                     /* the current state first */
        dg_xi_up_log = 1;                   /* logged outside the critical section */
    } else if (!configured) {
        dg_xi_ready = 0;
        return;
    }
    if (!dg_xi_wait || dg_us() - dg_xi_ready_us < DG_READY_US ||
        (usb_read_txcsr(dg_usb_id, DG_XI_EP) & TXCSRP_TxPktRdy)) {
        return;                             /* not collected yet: the newest waits */
    }
    dg_xi_wait = 0;
    usb_g_intr_write(dg_usb_id, DG_XI_EP, dg_xi, DG_XI_LEN);
    dg_xi_sent++;
}

/* The host's OUT packets: rumble 00 08 00 big small .. -> the controller's
 * 5-byte rumble report (impl/g7pro-fw notes/23: [en][LT][RT][left][right],
 * en 0x03 = left + right); the LED pattern (01 03 n) is ignored. USB
 * interrupt; dg_bt_output only copies. */
static void dg_xi_rx(struct usb_device_t *usb_device, u32 ep)
{
    u8 c[DG_XI_MAXP];
    u32 len = usb_g_intr_read(usb_device2id(usb_device), DG_XI_EP, c, sizeof(c), 0);
    if (len >= 5 && c[0] == 0x00 && c[1] == 0x08) {
        const u8 r[5] = { 0x03, 0, 0, c[3], c[4] };
        dg_bt_output(G7_HID_RID_KEYBOARD, r, sizeof(r));
        dg_xi_rumble++;
    }
}

static void dg_xi_reset(struct usb_device_t *usb_device, u32 itf)
{
    dg_xi_ready = 0;                        /* bus reset: set up again once configured */
}

static u32 dg_xi_itf_handler(struct usb_device_t *usb_device, struct usb_ctrlrequest *req)
{
    if (req == (void *)-1) {
        return 0;
    }
    u8 *tx = usb_get_setup_buffer(usb_device);
    int std = (req->bRequestType & USB_TYPE_MASK) == USB_TYPE_STANDARD;
    if (std && req->bRequest == USB_REQ_SET_INTERFACE) {
        usb_set_setup_phase(usb_device, (usb_device->bDeviceStates == USB_CONFIGURED && req->wValue == 0) ?
                            USB_EP0_STAGE_SETUP : USB_EP0_SET_STALL);
    } else if (std && req->bRequest == USB_REQ_GET_INTERFACE && !req->wValue && req->wLength == 1 &&
               usb_device->bDeviceStates == USB_CONFIGURED) {
        tx[0] = 0;
        usb_set_data_payload(usb_device, req, tx, 1);
    } else {
        usb_set_setup_phase(usb_device, USB_EP0_SET_STALL);   /* no HID or class requests here */
    }
    return 0;
}

/* Device requests (dg_main.c's gp_usb_setup, from the SDK's user_setup
 * filter): the Microsoft OS descriptors that bind Windows' Xbox driver. */
u32 dg_usb_setup(struct usb_device_t *usb_device, struct usb_ctrlrequest *req)
{
    if ((req->bRequestType & USB_TYPE_MASK) == USB_TYPE_STANDARD && req->bRequest == USB_REQ_GET_DESCRIPTOR &&
        HIBYTE(req->wValue) == USB_DT_STRING && LOBYTE(req->wValue) == DG_MS_OS_INDEX) {
        usb_set_data_payload(usb_device, req, (u8 *)dg_ms_os_string, sizeof(dg_ms_os_string));
        return 1;
    }
    if ((req->bRequestType & USB_TYPE_MASK) == USB_TYPE_VENDOR && req->bRequest == DG_MS_VENDOR_CODE) {
        if (req->wIndex == 0x0004) {
            usb_set_data_payload(usb_device, req, dg_ms_compat_id, sizeof(dg_ms_compat_id));
        } else {
            usb_set_setup_phase(usb_device, USB_EP0_SET_STALL);   /* no extended properties */
        }
        return 1;
    }
    return 0;
}
#else
u32 dg_usb_setup(struct usb_device_t *usb_device, struct usb_ctrlrequest *req)
{
    return 0;                               /* no device-level requests of our own */
}
#endif

static void dg_q_put(const u8 *rep, u8 len)
{
    if ((u8)(dg_q_head - dg_q_tail) >= DG_QUEUE) {
        dg_q_tail++;                        /* full: the oldest goes */
        dg_usb_qdrop++;
    }
    struct dg_rep *r = &dg_q[dg_q_head++ & (DG_QUEUE - 1)];
    r->len = len;
    memcpy(r->d, rep, len);
}

/* Nobody reads: old events are worth nothing, but what is held or released
 * now is, so the queue restarts from the current keyboard and consumer state. */
static void dg_q_restart(void)
{
    dg_q_head = dg_q_tail = 0;
    if (dg_last_kbd.len) {
        dg_q_put(dg_last_kbd.d, dg_last_kbd.len);
    }
    if (dg_last_cons.len) {
        dg_q_put(dg_last_cons.d, dg_last_cons.len);
    }
}

static int dg_usb_in_free(void)
{
    u32 csr = usb_read_txcsr(dg_usb_id, DG_HID_EP);
    if (!(csr & TXCSRP_TxPktRdy)) {
        if (dg_full_since == 0) {
            dg_flush_run = 0;
        }
        dg_full_since = 0;
        return 1;
    }
    u32 now = dg_us();
    if (!dg_full_since) {
        dg_full_since = now | 1;
    } else if (now - dg_full_since > DG_IN_STALE_US) {
        usb_write_txcsr(dg_usb_id, DG_HID_EP,
                        (csr & ~(TXCSRP_TxPktRdy | TXCSRP_UnderRun | TXCSRP_SentStall)) | TXCSRP_FlushFIFO);
        dg_usb_flushed++;
        dg_full_since = 0;
        dg_q_restart();
        if (++dg_flush_run >= 3) {          /* again and again: set the endpoint up afresh */
            dg_flush_run = 0;
            dg_ep_setup(dg_usb_id);
            usb_write_txcsr(dg_usb_id, DG_HID_EP, usb_read_txcsr(dg_usb_id, DG_HID_EP) | TXCSRP_ClrDataTog);
        }
    }
    return 0;
}

static void dg_usb_try_send(void)
{
    if (dg_usb_id < 0 || !dg_usb_ready || dg_us() - dg_ready_us < DG_READY_US || !dg_usb_in_free()) {
        return;
    }
    int q = dg_q_head != dg_q_tail;
    if (q && (!dg_pad_wait || dg_turn)) {
        struct dg_rep *r = &dg_q[dg_q_tail++ & (DG_QUEUE - 1)];
        dg_turn = 0;
        usb_g_intr_write(dg_usb_id, DG_HID_EP, r->d, r->len);
        dg_usb_sent++;
    } else if (dg_pad_wait) {
        dg_pad_wait = 0;
        dg_turn = 1;
        usb_g_intr_write(dg_usb_id, DG_HID_EP, dg_pad.d, dg_pad.len);
        dg_usb_sent++;
        u32 w = dg_us() - dg_pad_t;
        dg_wait_n++;
        dg_wait_sum += w;
        if (w > dg_wait_max) {
            dg_wait_max = w;
        }
    }
}

static u8 dg_rep_len(u8 id)
{
    return id == G7_HID_RID_GAMEPAD ? G7_HID_GAMEPAD_RPT_LEN : id == G7_HID_RID_KEYBOARD ? G7_HID_KEYBOARD_RPT_LEN :
           id == G7_HID_RID_CONSUMER ? G7_HID_CONSUMER_RPT_LEN : id == G7_HID_RID_MOUSE ? G7_HID_MOUSE_RPT_LEN : 0;
}

void dg_usb_report(const u8 *rep, u16 len)
{
    u8 want = len ? dg_rep_len(rep[0]) : 0;
    if (!want || len < want) {              /* not one of the descriptor's reports */
        dg_usb_refused++;
        return;
    }
    OS_ENTER_CRITICAL();
#if DG_XINPUT
    if (rep[0] == G7_HID_RID_GAMEPAD) {
        if (dg_xi_wait) {
            dg_xi_replaced++;
        }
        dg_xi_encode(rep);
        dg_xi_wait = 1;
        dg_xi_try_send();
        OS_EXIT_CRITICAL();
        return;
    }
#endif
    if (rep[0] == G7_HID_RID_GAMEPAD) {
        if (dg_pad_wait) {
            dg_usb_replaced++;
        }
        dg_pad.len = want;
        memcpy(dg_pad.d, rep, want);
        dg_pad_wait = 1;
        dg_pad_t = dg_us();
    } else {
        struct dg_rep *last = rep[0] == G7_HID_RID_KEYBOARD ? &dg_last_kbd :
                              rep[0] == G7_HID_RID_CONSUMER ? &dg_last_cons : NULL;
        if (last) {
            last->len = want;
            memcpy(last->d, rep, want);
        }
        dg_q_put(rep, want);
    }
    dg_usb_try_send();
    OS_EXIT_CRITICAL();
}

void dg_usb_neutral(void)
{
    static const u8 pad[G7_HID_GAMEPAD_RPT_LEN] = { G7_HID_RID_GAMEPAD, 0, 0, 0, 8, 128, 128, 0, 0, 128, 128 };
    static const u8 kbd[G7_HID_KEYBOARD_RPT_LEN] = { G7_HID_RID_KEYBOARD };
    static const u8 cons[G7_HID_CONSUMER_RPT_LEN] = { G7_HID_RID_CONSUMER };
    static const u8 mouse[G7_HID_MOUSE_RPT_LEN] = { G7_HID_RID_MOUSE };
    dg_usb_report(pad, sizeof(pad));
    dg_usb_report(kbd, sizeof(kbd));
    dg_usb_report(cons, sizeof(cons));
    dg_usb_report(mouse, sizeof(mouse));
}

static void dg_usb_send_tick(void *priv)
{
    OS_ENTER_CRITICAL();
    dg_usb_try_send();
#if DG_XINPUT
    dg_xi_try_send();
#endif
    OS_EXIT_CRITICAL();
#if DG_XINPUT
    if (dg_xi_up_log) {
        dg_xi_up_log = 0;
        gp_log("usb: configured: XInput gamepad 3537:%04x up", DG_PID);
    }
#endif
}

/* ---- The bootloader command (SET_REPORT on EP0) --------------------------------- */
static void dg_isp_later(void *priv)
{
    dg_enter_bootloader();
}

static u32 dg_set_report(struct usb_device_t *usb_device, struct usb_ctrlrequest *setup)
{
    u8 buf[DG_HID_MAXP];
    u32 len = MIN(sizeof(buf), setup->wLength);
    usb_read_ep0(usb_device2id(usb_device), buf, len);
    if (len >= 4 && buf[0] == 0x0F && buf[1] == 0x17 && buf[2] == 0x55 && buf[3] == 0x88) {
        gp_log("usb: 0F 17 55 88: entering the USB bootloader");
        usr_timeout_add(NULL, dg_isp_later, 50, 1);   /* let the transfer finish */
    } else if (len >= 6 && buf[0] == G7_HID_RID_KEYBOARD) {
        /* Report 3 with >= 5 bytes: rumble (impl/g7pro-fw notes/23), to the
         * controller. The 1-byte keyboard LED report is not passed on. */
        dg_bt_output(buf[0], buf + 1, len - 1);
    }
    return USB_EP0_STAGE_SETUP;             /* anything else (keyboard LEDs): accepted, ignored */
}

/* ---- The HID interface -------------------------------------------------------- */
static void dg_itf_reset(struct usb_device_t *usb_device, u32 itf)
{
    dg_usb_ready = 0;                       /* bus reset: enumerating again */
    dg_bus_reset_n++;
    dg_ep_setup(usb_device2id(usb_device));
}

static u32 dg_itf_handler(struct usb_device_t *usb_device, struct usb_ctrlrequest *req)
{
    if (req == (void *)-1) {
        return 0;
    }
    u8 *tx = usb_get_setup_buffer(usb_device);
    switch (req->bRequestType & USB_TYPE_MASK) {
    case USB_TYPE_STANDARD:
        switch (req->bRequest) {
        case USB_REQ_GET_DESCRIPTOR:
            if (HIBYTE(req->wValue) == USB_HID_DT_HID) {
                usb_set_data_payload(usb_device, req, (u8 *)dg_itf_desc + USB_DT_INTERFACE_SIZE, 9);
            } else if (HIBYTE(req->wValue) == USB_HID_DT_REPORT) {
                if (!dg_usb_ready) {
                    dg_ep_setup(usb_device2id(usb_device));   /* once per bus reset */
                }
                usb_set_data_payload(usb_device, req, dg_report_desc, sizeof(dg_report_desc));
                if (!dg_usb_ready) {
                    dg_ready_us = dg_us();
                    dg_usb_ready = 1;
                    gp_log("usb: the host opened the HID interface");
                }
            } else {
                usb_set_setup_phase(usb_device, USB_EP0_SET_STALL);
            }
            break;
        case USB_REQ_SET_INTERFACE:
            usb_set_setup_phase(usb_device, (usb_device->bDeviceStates == USB_CONFIGURED && req->wValue == 0) ?
                                USB_EP0_STAGE_SETUP : USB_EP0_SET_STALL);
            break;
        case USB_REQ_GET_INTERFACE:
            if (req->wValue || req->wLength != 1 || usb_device->bDeviceStates != USB_CONFIGURED) {
                usb_set_setup_phase(usb_device, USB_EP0_SET_STALL);
            } else {
                tx[0] = 0;
                usb_set_data_payload(usb_device, req, tx, 1);
            }
            break;
        default:
            usb_set_setup_phase(usb_device, USB_EP0_SET_STALL);
            break;
        }
        break;
    case USB_TYPE_CLASS:
        switch (req->bRequest) {
        case USB_REQ_SET_IDLE:
            usb_set_setup_phase(usb_device, USB_EP0_STAGE_SETUP);
            break;
        case USB_REQ_GET_IDLE:
            tx[0] = 0;
            usb_set_data_payload(usb_device, req, tx, 1);
            break;
        case USB_REQ_SET_REPORT:
            usb_set_setup_recv(usb_device, dg_set_report);
            break;
        default:
            usb_set_setup_phase(usb_device, USB_EP0_SET_STALL);
            break;
        }
        break;
    default:
        usb_set_setup_phase(usb_device, USB_EP0_SET_STALL);
        break;
    }
    return 0;
}

u32 hid_register(const usb_dev usb_id)
{
    static u8 timer_on;
#if DG_XINPUT
    const u8 *u = g7_hid_desc_unified;
    if (u[DG_PAD_COL_AT + 3] != 0x05 || u[DG_PAD_COL_AT + DG_PAD_COL_LEN - 1] != 0xC0) {
        gp_log("ERROR usb: the unified descriptor's gamepad collection moved");   /* test_hid checks it */
    }
    memcpy(dg_report_desc, u, DG_PAD_COL_AT);
    memcpy(dg_report_desc + DG_PAD_COL_AT, u + DG_PAD_COL_AT + DG_PAD_COL_LEN,
           G7_HID_DESC_UNIFIED_LEN - DG_PAD_COL_AT - DG_PAD_COL_LEN);
    memcpy(dg_report_desc + G7_HID_DESC_UNIFIED_LEN - DG_PAD_COL_LEN, dg_vendor_desc, sizeof(dg_vendor_desc));
    dg_xi_in_dma = usb_alloc_ep_dmabuffer(usb_id, DG_XI_EP | USB_DIR_IN, DG_XI_MAXP);
    dg_xi_out_dma = usb_alloc_ep_dmabuffer(usb_id, DG_XI_EP, DG_XI_MAXP);
    dg_xi_ready = 0;
#else
    memcpy(dg_report_desc, g7_hid_desc_unified, G7_HID_DESC_UNIFIED_LEN);
    memcpy(dg_report_desc + G7_HID_DESC_UNIFIED_LEN, dg_vendor_desc, sizeof(dg_vendor_desc));
#endif
    if (!timer_on) {
        timer_on = 1;
        usr_timer_add(NULL, dg_usb_send_tick, 2, 1);
    }
    dg_ep_in_dma = usb_alloc_ep_dmabuffer(usb_id, DG_HID_EP | USB_DIR_IN, DG_HID_MAXP);
    return 0;
}

void hid_release(const usb_dev usb_id)
{
    dg_usb_ready = 0;
}

u32 hid_desc_config(const usb_dev usb_id, u8 *ptr, u32 *cur_itf_num)
{
    u32 n = 0;
#if DG_XINPUT
    memcpy(ptr, dg_xi_itf_desc, sizeof(dg_xi_itf_desc));
    ptr[2] = *cur_itf_num;
    dg_ms_compat_id[DG_MS_COMPAT_ITF_AT] = *cur_itf_num;
    if (usb_set_interface_hander(usb_id, *cur_itf_num, dg_xi_itf_handler) != *cur_itf_num ||
        usb_set_reset_hander(usb_id, *cur_itf_num, dg_xi_reset) != *cur_itf_num) {
        gp_log("ERROR usb: XInput interface handlers refused");
    }
    (*cur_itf_num)++;
    n = sizeof(dg_xi_itf_desc);
    ptr += n;
#endif
    memcpy(ptr, dg_itf_desc, sizeof(dg_itf_desc));
    ptr[2] = *cur_itf_num;
    if (usb_set_interface_hander(usb_id, *cur_itf_num, dg_itf_handler) != *cur_itf_num ||
        usb_set_reset_hander(usb_id, *cur_itf_num, dg_itf_reset) != *cur_itf_num) {
        gp_log("ERROR usb: HID interface handlers refused");
    }
    (*cur_itf_num)++;
    return n + sizeof(dg_itf_desc);
}

void dg_usb_dump(void)
{
    gp_log("usb: id %d, ready %u, IN csr %04x, sent %u, replaced %u, flushed %u, queue drops %u, refused %u",
           dg_usb_id, dg_usb_ready, dg_usb_id >= 0 ? (unsigned)usb_read_txcsr(dg_usb_id, DG_HID_EP) : 0,
           (unsigned)dg_usb_sent, (unsigned)dg_usb_replaced, (unsigned)dg_usb_flushed, (unsigned)dg_usb_qdrop,
           (unsigned)dg_usb_refused);
#if DG_XINPUT
    gp_log("usb: XInput 3537:%04x ready %u, IN csr %04x, sent %u, replaced %u, rumble %u",
           DG_PID, dg_xi_ready, dg_usb_id >= 0 ? (unsigned)usb_read_txcsr(dg_usb_id, DG_XI_EP) : 0,
           (unsigned)dg_xi_sent, (unsigned)dg_xi_replaced, (unsigned)dg_xi_rumble);
#endif
    struct usb_device_t *dev = dg_usb_id >= 0 ? usb_id2device(dg_usb_id) : NULL;
    gp_log("usb: device state %u, bus resets %u, device descriptor built %u times",
           dev ? dev->bDeviceStates : 0, (unsigned)dg_bus_reset_n, (unsigned)dg_dev_desc_n);
}

int dg_usb_configured(void)
{
    struct usb_device_t *dev = dg_usb_id >= 0 ? usb_id2device(dg_usb_id) : NULL;
    return dev && dev->bDeviceStates == USB_CONFIGURED;
}

/* ---- Device descriptor and strings ------------------------------------------- */
void get_device_descriptor(u8 *ptr)
{
    const u8 d[USB_DT_DEVICE_SIZE] = {
        USB_DT_DEVICE_SIZE, USB_DT_DEVICE,
        0x00, 0x02,                         /* USB 2.0 */
        0xef, 0x02, 0x01,                   /* composite with interface association (CDC) */
        EP0_SETUP_LEN,
        LOBYTE(DG_VID), HIBYTE(DG_VID), LOBYTE(DG_PID), HIBYTE(DG_PID), LOBYTE(DG_BCD), HIBYTE(DG_BCD),
        0x01, 0x02, 0x03, 0x01,
    };
    memcpy(ptr, d, sizeof(d));
    dg_dev_desc_n++;
}

static void dg_usb_string(u8 *ptr, const char *a)
{
    int n = 2;
    for (const char *s = a; *s && n < 64; s++, n += 2) {
        ptr[n] = *s;
        ptr[n + 1] = 0;
    }
    ptr[0] = n;
    ptr[1] = USB_DT_STRING;
}

void get_manufacture_str(u8 *ptr)
{
    dg_usb_string(ptr, GP_VENDOR_NAME);
}

void get_product_str(u8 *ptr)
{
    dg_usb_string(ptr, GP_PRODUCT_NAME);
}

/* ---- Up and down (app task) ---------------------------------------------------- */
int dg_usb_event(struct sys_event *e)
{
    if ((u32)e->arg != DEVICE_EVENT_FROM_OTG) {
        return 0;
    }
    const char *msg = (const char *)e->u.dev.value;
    if (msg[0] != 's') {                    /* only device ("slave") mode */
        return 1;
    }
    if (e->u.dev.event == DEVICE_EVENT_IN) {
        int id = msg[2] - '0';
        dg_crumb(7);
        dg_usb_ready = 0;
        gp_log("usb: host on the cable");
        usb_device_mode(id, HID_CLASS | CDC_CLASS);
        dg_usb_id = id;
        gp_log_usb_attach(id);
    } else if (e->u.dev.event == DEVICE_EVENT_OUT && dg_usb_id >= 0) {
        int id = dg_usb_id;
        dg_usb_id = -1;
        dg_usb_ready = 0;
        gp_log_usb_attach(-1);
        usb_device_mode(id, 0);
        usb_sie_close(id);
        gp_log("usb: host gone");
    }
    return 1;
}

#endif
