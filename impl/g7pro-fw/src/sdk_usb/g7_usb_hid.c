/* g7_usb_hid.c: the wired gamepad (switch in the middle, notes/24).
 *
 * One HID interface with the controller's unified report descriptor (gamepad
 * 1, consumer 2, keyboard 3, mouse 9: the same bytes it uses over Bluetooth
 * and the receiver uses on its USB), next to the CDC debug log. It is part
 * of the USB device only after g7_usb_reenum(1) (WIRED mode): every other
 * boot enumerates CDC only, as before.
 *
 * Adapted from impl/g7pro-dongle/board/dg_usb.c (itself derived from
 * c2-open-firmware's dg_usb.c, Apache-2.0), without the receiver's vendor
 * collection (the controller enters UBOOT through the CDC `boot` command).
 *
 * Every SDK endpoint-register helper (usb_read_txcsr, usb_write_txcsr, ...)
 * selects the endpoint index itself with interrupts off, so sends from the
 * usr_timer interrupt and the log task's CDC writes do not disturb each
 * other (checked in the linked cpu.a code, 2026-12-26). */
#include "usb/device/usb_stack.h"
#include "usb/device/hid.h"
#include "usb/device/descriptor.h"
#include "usb_config.h"
#include "os/os_api.h"
#include "system/timer.h"
#include <string.h>

#include "g7_hid.h"
#include "g7_log.h"
#include "g7_usb.h"

#if !G7_WIRED_HID
/* Built without the wired gamepad (Makefile G7_WIRED_HID=0): the USB device
 * is CDC only, exactly as before; WIRED mode has no gamepad. */
int g7_usb_hid_ready(void) { return 0; }
int g7_usb_hid_report(const uint8_t *rep, uint32_t len) { (void)rep; (void)len; return -1; }
void g7_usb_hid_poll(void) {}
void g7_usb_hid_dump(void) { g7_log("usbhid: not in this build (G7_WIRED_HID=0)"); }
#else

extern void g7_rumble_post(const uint8_t *d, unsigned n);

#define G7_UH_MAXP          64
#define G7_UH_READY_MS      100u    /* quiet after the descriptor fetch (dongle/C2: early writes stuck the endpoint) */
#define G7_UH_STALE_MS      50u     /* a report the host did not collect for this long is flushed */
#define G7_UH_TICK_MS       2u      /* send pump (usr_timer, interrupt context) */

static const u8 g7_uh_itf_desc[] = {
    USB_DT_INTERFACE_SIZE, USB_DT_INTERFACE,
    0x00,                                   /* bInterfaceNumber: set in hid_desc_config */
    0x00, 0x01, USB_CLASS_HID, 0x00, 0x00, 0x00,
    0x09, USB_HID_DT_HID, 0x11, 0x01, 0x00, 0x01, 0x22,
    LOBYTE(G7_HID_DESC_UNIFIED_LEN), HIBYTE(G7_HID_DESC_UNIFIED_LEN),
    USB_DT_ENDPOINT_SIZE, USB_DT_ENDPOINT,
    USB_DIR_IN | HID_EP_IN, USB_ENDPOINT_XFER_INT,
    LOBYTE(G7_UH_MAXP), HIBYTE(G7_UH_MAXP),
    0x01,                                   /* 1 ms */
};

static volatile s8 g7_uh_id = -1;
static volatile u8 g7_uh_ready;             /* the host fetched the report descriptor */
static u32 g7_uh_ready_ms;
static u8 *g7_uh_ep_dma;
volatile u32 g7_uh_opened_n, g7_uh_bus_resets, g7_uh_rumble_n;

/* ---- Reports to the host ------------------------------------------------------
 * The gamepad report is a state: newest wins. Keyboard, consumer and mouse
 * reports are events (a press and its release, movement), kept in order in a
 * queue. When both wait they alternate. One writer at a time: everything here
 * runs with interrupts off. */
#define G7_UH_REP_MAX       G7_HID_KEYBOARD_RPT_LEN
#define G7_UH_QUEUE         16              /* power of two */
struct g7_uh_rep { u8 len; u8 d[G7_UH_REP_MAX]; };
static struct g7_uh_rep g7_uh_pad, g7_uh_q[G7_UH_QUEUE], g7_uh_last_kbd, g7_uh_last_cons;
static u8 g7_uh_q_head, g7_uh_q_tail, g7_uh_pad_wait, g7_uh_turn, g7_uh_flush_run;
static u32 g7_uh_full_since;                /* the IN endpoint has held a packet since (ms | 1), 0: free */
volatile u32 g7_uh_sent, g7_uh_replaced, g7_uh_flushed, g7_uh_refused, g7_uh_qdrop;

static u32 g7_uh_ms(void)
{
    return (u32)jiffies_msec();
}

static void g7_uh_ep_setup(usb_dev id)
{
    usb_g_ep_config(id, HID_EP_IN | USB_DIR_IN, USB_ENDPOINT_XFER_INT, 0, g7_uh_ep_dma, G7_UH_MAXP);
    usb_enable_ep(id, HID_EP_IN);
}

static void g7_uh_q_put(const u8 *rep, u8 len)
{
    if ((u8)(g7_uh_q_head - g7_uh_q_tail) >= G7_UH_QUEUE) {
        g7_uh_q_tail++;                     /* full: the oldest goes */
        g7_uh_qdrop++;
    }
    struct g7_uh_rep *r = &g7_uh_q[g7_uh_q_head++ & (G7_UH_QUEUE - 1)];
    r->len = len;
    memcpy(r->d, rep, len);
}

/* Nobody reads: old events are worth nothing, but what is held or released
 * now is, so the queue restarts from the current keyboard and consumer state. */
static void g7_uh_q_restart(void)
{
    g7_uh_q_head = g7_uh_q_tail = 0;
    if (g7_uh_last_kbd.len) {
        g7_uh_q_put(g7_uh_last_kbd.d, g7_uh_last_kbd.len);
    }
    if (g7_uh_last_cons.len) {
        g7_uh_q_put(g7_uh_last_cons.d, g7_uh_last_cons.len);
    }
}

static int g7_uh_in_free(void)
{
    u32 csr = usb_read_txcsr(g7_uh_id, HID_EP_IN);
    if (!(csr & TXCSRP_TxPktRdy)) {
        if (g7_uh_full_since == 0) {
            g7_uh_flush_run = 0;
        }
        g7_uh_full_since = 0;
        return 1;
    }
    u32 now = g7_uh_ms();
    if (!g7_uh_full_since) {
        g7_uh_full_since = now | 1u;
    } else if (now - g7_uh_full_since > G7_UH_STALE_MS) {
        usb_write_txcsr(g7_uh_id, HID_EP_IN,
                        (csr & ~(TXCSRP_TxPktRdy | TXCSRP_UnderRun | TXCSRP_SentStall)) | TXCSRP_FlushFIFO);
        g7_uh_flushed++;
        g7_uh_full_since = 0;
        g7_uh_q_restart();
        if (++g7_uh_flush_run >= 3) {       /* again and again: set the endpoint up afresh */
            g7_uh_flush_run = 0;
            g7_uh_ep_setup(g7_uh_id);
            usb_write_txcsr(g7_uh_id, HID_EP_IN, usb_read_txcsr(g7_uh_id, HID_EP_IN) | TXCSRP_ClrDataTog);
        }
    }
    return 0;
}

static void g7_uh_try_send(void)
{
    if (g7_uh_id < 0 || !g7_uh_ready || g7_uh_ms() - g7_uh_ready_ms < G7_UH_READY_MS || !g7_uh_in_free()) {
        return;
    }
    int q = g7_uh_q_head != g7_uh_q_tail;
    if (q && (!g7_uh_pad_wait || g7_uh_turn)) {
        struct g7_uh_rep *r = &g7_uh_q[g7_uh_q_tail++ & (G7_UH_QUEUE - 1)];
        g7_uh_turn = 0;
        usb_g_intr_write(g7_uh_id, HID_EP_IN, r->d, r->len);
        g7_uh_sent++;
    } else if (g7_uh_pad_wait) {
        g7_uh_pad_wait = 0;
        g7_uh_turn = 1;
        usb_g_intr_write(g7_uh_id, HID_EP_IN, g7_uh_pad.d, g7_uh_pad.len);
        g7_uh_sent++;
    }
}

static u8 g7_uh_rep_len(u8 id)
{
    return id == G7_HID_RID_GAMEPAD ? G7_HID_GAMEPAD_RPT_LEN : id == G7_HID_RID_KEYBOARD ? G7_HID_KEYBOARD_RPT_LEN :
           id == G7_HID_RID_CONSUMER ? G7_HID_CONSUMER_RPT_LEN : id == G7_HID_RID_MOUSE ? G7_HID_MOUSE_RPT_LEN : 0;
}

int g7_usb_hid_ready(void)
{
    return g7_uh_id >= 0 && g7_uh_ready && g7_uh_ms() - g7_uh_ready_ms >= G7_UH_READY_MS;
}

int g7_usb_hid_report(const uint8_t *rep, uint32_t len)
{
    u8 want = len ? g7_uh_rep_len(rep[0]) : 0;
    if (!want || len < want) {              /* not one of the descriptor's reports */
        g7_uh_refused++;
        return -1;
    }
    if (!g7_usb_hid_ready()) {
        return -1;
    }
    OS_ENTER_CRITICAL();
    if (rep[0] == G7_HID_RID_GAMEPAD) {
        if (g7_uh_pad_wait) {
            g7_uh_replaced++;
        }
        g7_uh_pad.len = want;
        memcpy(g7_uh_pad.d, rep, want);
        g7_uh_pad_wait = 1;
    } else {
        struct g7_uh_rep *last = rep[0] == G7_HID_RID_KEYBOARD ? &g7_uh_last_kbd :
                                 rep[0] == G7_HID_RID_CONSUMER ? &g7_uh_last_cons : NULL;
        if (last) {
            last->len = want;
            memcpy(last->d, rep, want);
        }
        g7_uh_q_put(rep, want);
    }
    g7_uh_try_send();
    OS_EXIT_CRITICAL();
    return 0;
}

static void g7_uh_send_tick(void *priv)
{
    (void)priv;
    OS_ENTER_CRITICAL();
    g7_uh_try_send();
    OS_EXIT_CRITICAL();
}

/* ---- Output reports (SET_REPORT on EP0) ------------------------------------------
 * Report 3 with >= 5 payload bytes is rumble (notes/23), as over Bluetooth;
 * the 1-byte keyboard LED report is accepted and ignored. */
static u32 g7_uh_set_report(struct usb_device_t *usb_device, struct usb_ctrlrequest *setup)
{
    u8 buf[G7_UH_MAXP];
    u32 len = MIN(sizeof(buf), setup->wLength);
    usb_read_ep0(usb_device2id(usb_device), buf, len);
    if (len >= 6 && buf[0] == G7_HID_RID_KEYBOARD) {
        g7_rumble_post(buf + 1, len - 1);
        g7_uh_rumble_n++;
    }
    return USB_EP0_STAGE_SETUP;
}

/* ---- The HID interface ------------------------------------------------------- */
static void g7_uh_itf_reset(struct usb_device_t *usb_device, u32 itf)
{
    (void)itf;
    g7_uh_ready = 0;                        /* bus reset: enumerating again */
    g7_uh_bus_resets++;
    g7_uh_ep_setup(usb_device2id(usb_device));
}

static u32 g7_uh_itf_handler(struct usb_device_t *usb_device, struct usb_ctrlrequest *req)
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
                usb_set_data_payload(usb_device, req, (u8 *)g7_uh_itf_desc + USB_DT_INTERFACE_SIZE, 9);
            } else if (HIBYTE(req->wValue) == USB_HID_DT_REPORT) {
                if (!g7_uh_ready) {
                    g7_uh_ep_setup(usb_device2id(usb_device));   /* once per bus reset */
                }
                usb_set_data_payload(usb_device, req, (u8 *)g7_hid_desc_unified, G7_HID_DESC_UNIFIED_LEN);
                if (!g7_uh_ready) {
                    g7_uh_ready_ms = g7_uh_ms();
                    g7_uh_ready = 1;
                    g7_uh_opened_n++;       /* logged by g7_usb_hid_poll (task context) */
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
            usb_set_setup_recv(usb_device, g7_uh_set_report);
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

/* SDK class hooks: called by usb_device_mode() only when HID_CLASS is in the
 * class mask (g7_usb_reenum(1)), never on the boot path's CDC-only mode. */
u32 hid_register(const usb_dev usb_id)
{
    static u8 timer_on;
    OS_ENTER_CRITICAL();
    g7_uh_q_head = g7_uh_q_tail = 0;
    g7_uh_pad_wait = 0;
    g7_uh_full_since = 0;
    g7_uh_last_kbd.len = g7_uh_last_cons.len = 0;
    OS_EXIT_CRITICAL();
    g7_uh_ep_dma = usb_alloc_ep_dmabuffer(usb_id, HID_EP_IN | USB_DIR_IN, G7_UH_MAXP);
    g7_uh_id = (s8)usb_id;
    if (!timer_on) {
        timer_on = 1;
        usr_timer_add(NULL, g7_uh_send_tick, G7_UH_TICK_MS, 1);
    }
    return 0;
}

void hid_release(const usb_dev usb_id)
{
    (void)usb_id;
    g7_uh_ready = 0;
    g7_uh_id = -1;
}

u32 hid_desc_config(const usb_dev usb_id, u8 *ptr, u32 *cur_itf_num)
{
    memcpy(ptr, g7_uh_itf_desc, sizeof(g7_uh_itf_desc));
    ptr[2] = *cur_itf_num;
    if (usb_set_interface_hander(usb_id, *cur_itf_num, g7_uh_itf_handler) != *cur_itf_num ||
        usb_set_reset_hander(usb_id, *cur_itf_num, g7_uh_itf_reset) != *cur_itf_num) {
        g7_log("ERROR usb: HID interface handlers refused");
    }
    (*cur_itf_num)++;
    return sizeof(g7_uh_itf_desc);
}

/* Task context: report what the interrupt-side handlers saw. */
void g7_usb_hid_poll(void)
{
    static u32 opened_seen, resets_seen;
    if (g7_uh_opened_n != opened_seen) {
        opened_seen = g7_uh_opened_n;
        g7_log("usb: the host opened the HID interface (gamepad on the cable)");
    }
    if (g7_uh_bus_resets != resets_seen) {
        resets_seen = g7_uh_bus_resets;
        g7_log("usb: bus reset %u (HID)", (unsigned)resets_seen);
    }
}

void g7_usb_hid_dump(void)
{
    g7_log("usbhid: on %u id %d ready %u IN csr %04x sent %u replaced %u flushed %u qdrop %u refused %u rumble %u",
           (unsigned)g7_usb_hid_on, (int)g7_uh_id, (unsigned)g7_uh_ready,
           g7_uh_id >= 0 ? (unsigned)(usb_read_txcsr(g7_uh_id, HID_EP_IN) & 0xFFFFu) : 0u,
           (unsigned)g7_uh_sent, (unsigned)g7_uh_replaced, (unsigned)g7_uh_flushed,
           (unsigned)g7_uh_qdrop, (unsigned)g7_uh_refused, (unsigned)g7_uh_rumble_n);
    struct usb_device_t *dev = g7_uh_id >= 0 ? usb_id2device(g7_uh_id) : NULL;
    g7_log("usbhid: device state %u, opened %u, bus resets %u, re-enumerations %u",
           dev ? (unsigned)dev->bDeviceStates : 0u, (unsigned)g7_uh_opened_n,
           (unsigned)g7_uh_bus_resets, (unsigned)g7_usb_reenum_n);
}

#endif /* G7_WIRED_HID */
