/* USB CDC debug transport for the G7 Pro Stage-1 image.
 *
 * Strong device-descriptor/string hooks override the weak SDK defaults in
 * cpu.a(descriptor.c.o) and strongly scope the device to a log-only CDC ACM
 * identity (VID 0x3537, PID 0x01AB).  The CDC class setup itself is the SDK's
 * usb_device_mode()/cdc_register() path (our patched local g7_cdc.c).
 *
 * The target-side log task only calls the wrappers below; g7_usb_port_open()
 * lets it check DTR/RTS before touching any USB register, so the emulator
 * never enters unmodeled USB MMIO paths.
 */
#include "usb/device/usb_stack.h"
#include "usb/device/cdc.h"
#include "usb/device/descriptor.h"
#include "usb_config.h"
#include "g7_usb.h"

extern void os_time_dly(int ticks);

volatile u32 g7_usb_started;
volatile u32 g7_usb_rc;
__attribute__((used)) volatile u32 g7_usb_open_seen;

/* Wired gamepad (notes/24): the HID interface joins the device only when
 * app_core asks for it (WIRED mode) and the log task re-enumerates. */
volatile u32 g7_usb_hid_on;     /* HID is part of the current enumeration */
volatile u32 g7_usb_want_hid;   /* app_core's request */
volatile u32 g7_usb_reenum_n;

#define G7_USB_PID_CDC      0x01ABu     /* log only: every boot, every non-middle mode */
#define G7_USB_PID_WIRED    0x01ADu     /* HID + CDC: its own PID so hosts do not reuse
                                         * the CDC-only configuration they cached */

/* ---- Device descriptor and strings ---------------------------------------- */
void get_device_descriptor(u8 *ptr)
{
    const u32 hid = g7_usb_hid_on;
    const u32 pid = hid ? G7_USB_PID_WIRED : G7_USB_PID_CDC;
    const u8 d[USB_DT_DEVICE_SIZE] = {
        USB_DT_DEVICE_SIZE, USB_DT_DEVICE,
        0x00, 0x02,          /* bcdUSB 2.00 (as stock / c2 log-only) */
        /* CDC only: class at interface level (unchanged since Stage 1).
         * HID + CDC: composite with interface association (as the receiver). */
        (u8)(hid ? 0xEF : 0x00), (u8)(hid ? 0x02 : 0x00), (u8)(hid ? 0x01 : 0x00),
        EP0_SETUP_LEN,       /* bMaxPacketSize0 = 64 */
        0x37, 0x35,          /* idVendor  0x3537 (GameSir) */
        (u8)(pid & 0xFFu), (u8)(pid >> 8),
        0x00, 0x01,          /* bcdDevice 1.00 */
        0x01, 0x02, 0x03,    /* manufacturer, product, serial strings */
        0x01,                /* one configuration */
    };
    for (u32 i = 0; i < sizeof(d); i++) {
        ptr[i] = d[i];
    }
}

/* ASCII -> USB string descriptor, at most 31 chars (64 bytes; one control
 * packet). */
static void g7_usb_string(u8 *ptr, const char *a, const char *b)
{
    u32 n = 2;
    for (const char *s = a; s && *s && n < 64; s++, n += 2) {
        ptr[n] = (u8)*s;
        ptr[n + 1] = 0;
    }
    for (const char *s = b; s && *s && n < 64; s++, n += 2) {
        ptr[n] = (u8)*s;
        ptr[n + 1] = 0;
    }
    ptr[0] = (u8)n;
    ptr[1] = USB_DT_STRING;
}

void get_language_str(u8 *ptr)
{
    ptr[0] = 0x04;
    ptr[1] = USB_DT_STRING;
    ptr[2] = 0x09;
    ptr[3] = 0x04;
}

void get_manufacture_str(u8 *ptr)
{
    g7_usb_string(ptr, "GameSir", NULL);
}

void get_product_str(u8 *ptr)
{
    g7_usb_string(ptr, g7_usb_hid_on ? "G7 Pro" : "G7 Pro debug log", NULL);
}

void get_iserialnumber_str(u8 *ptr)
{
    g7_usb_string(ptr, "G7PRO000001", NULL);
}

/* Microsoft OS 1.0 string descriptor (0xEE): "MSFT100" + vendor code 1.
 * Not required for CDC ACM; answers the Windows probe with a valid string,
 * and vendor request 0x01 is stalled by the SDK setup filter. */
void get_string_ee(u8 *ptr)
{
    const u8 s[18] = {
        0x12, USB_DT_STRING,
        'M', 0, 'S', 0, 'F', 0, 'T', 0, '1', 0, '0', 0,
        0x01, 0x00
    };
    for (u32 i = 0; i < sizeof(s); i++) {
        ptr[i] = s[i];
    }
}

/* ---- CDC transport -------------------------------------------------------- */
static void (*g7_cdc_rx_cb)(void);

static void g7_usb_cdc_wakeup(struct usb_device_t *usb_device)
{
    (void)usb_device;
    if (g7_cdc_rx_cb) {
        g7_cdc_rx_cb();
    }
}

void g7_usb_attach_cdc_rx(void (*cb)(void))
{
    g7_cdc_rx_cb = cb;
    cdc_set_wakeup_handler(g7_usb_cdc_wakeup);
}

int g7_usb_port_open(void)
{
    if (g7_cdc_port_open()) {
        g7_usb_open_seen = 1u;
        return 1;
    }
    return 0;
}

int g7_usb_tx_ready(void)
{
    return (usb_read_txcsr(0, CDC_DATA_EP_IN) & TXCSRP_TxPktRdy) == 0u ? 1 : 0;
}

/* Raw endpoint status for usbdiag (log task only: CSR access is indexed). */
u32 g7_usb_txcsr(void)
{
    return usb_read_txcsr(0, CDC_DATA_EP_IN);
}

u32 g7_usb_rxcsr(void)
{
    return usb_read_rxcsr(0, CDC_DATA_EP_OUT);
}

u32 g7_usb_rxcount(void)
{
    return usb_read_rxcount(0, CDC_DATA_EP_OUT);
}

/* Release a received packet the SDK read cannot consume: the same CSR write
 * usb_g_bulk_read does after copying (keep RxPktRdy/FIFOFull/DataError/
 * ClrDataTog/high bits, clear OverRun/SendStall/SentStall/IncompRx, set
 * FlushFIFO). */
void g7_usb_rx_release(void)
{
    u32 csr = usb_read_rxcsr(0, CDC_DATA_EP_OUT);
    usb_write_rxcsr(0, CDC_DATA_EP_OUT, (csr & 0xFE8Bu) | RXCSRP_FlushFIFO);
}

u32 g7_usb_read(u8 *buf, u32 len)
{
    return cdc_read_data(0, buf, len);
}

u32 g7_usb_write(const u8 *buf, u32 len)
{
    return cdc_write_data(0, (u8 *)buf, len);
}

/* Log task only (it owns every CDC call, so nothing writes CDC while the
 * class is released and registered again). Re-enumerates when app_core's
 * request differs from the current device: D+/D- released (the SDK holds
 * them 150 ms), SIE off, 300 ms detached so the host drops the old device,
 * then the new class set. */
void g7_usb_service(void)
{
    u32 want = g7_usb_want_hid ? 1u : 0u;
    if (!g7_usb_started || want == g7_usb_hid_on) {
        return;
    }
#if !G7_WIRED_HID
    return;                     /* built without the wired gamepad */
#elif defined(G7_EMU_BUILD)
    g7_usb_hid_on = want;
    g7_usb_reenum_n++;
#else
    (void)usb_device_mode(0, 0);
    usb_sie_close(0);
    os_time_dly(30);
    g7_usb_hid_on = want;
    g7_usb_rc = (u32)usb_device_mode(0, want ? (HID_CLASS | CDC_CLASS) : CDC_CLASS);
    if (g7_cdc_rx_cb) {
        cdc_set_wakeup_handler(g7_usb_cdc_wakeup);  /* the new CDC handle starts empty */
    }
    g7_usb_reenum_n++;
#endif
}

int g7_usb_start(void)
{
    g7_usb_started = 0u;
    g7_usb_rc = 0xFFFFFFFFu;
#ifdef G7_EMU_BUILD
    /* pi32emu (emulator smoke image only) does not model the USB SIE MMIO:
     * the SDK's musb_write_usb() waits 20,000 iterations per register write
     * for a pending bit that never sets.  Skip only the hardware bring-up;
     * the log ring/task and diagnostic paths under test are identical.  The
     * flashable target build never defines G7_EMU_BUILD. */
    g7_usb_rc = 0u;
    g7_usb_started = 1u;
    return 0;
#else
    int rc = usb_device_mode(0, CDC_CLASS);
    g7_usb_rc = (u32)rc;
    g7_usb_started = 1u;
    return rc;
#endif
}
