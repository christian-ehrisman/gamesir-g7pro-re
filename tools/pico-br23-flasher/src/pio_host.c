/*
 * pio_host.c - PIO USB host for BR23 UBOOT1.00 (4c4a:2342, INQUIRY BR23 /
 * UBOOT1.00).  Adapted from FM-1 Transporter (MIT, Copyright (c) 2026
 * kurogedelic). See LICENSE.
 */

#include "pio_host.h"

#include <stdio.h>
#include <string.h>

#include "pico/stdlib.h"
#include "hardware/dma.h"
#include "hardware/gpio.h"
#include "hardware/watchdog.h"
#include "pio_usb.h"
#include "tusb.h"
#include "class/msc/msc.h"

#include "log.h"
#include "jieli_uboot.h"
#include "recovery.h"
#include "storage_layout.h"
#include "transporter_proto.h"

#define HOST_RHPORT 1
#define G7P_UBOOT_VID 0x4C4A
#define G7P_UBOOT_PID 0x2342
#define G7P_UBOOT_VENDOR "BR23"
#define G7P_UBOOT_PRODUCT "UBOOT1.00"
#define XFER_TIMEOUT_MS 2000
#define FIRST_CBW_DELAY_MS 1500 /* keep the proven post-mount BOT timing */
#define INQUIRY_RETRY_MS 300
#define INQUIRY_TRIES 30
#define ATTACH_STATUS_MS 2000
#define REATTACH_AFTER_MS 3000
#define REATTACH_MAX 3
#define REATTACH_SCRATCH 1
#define PROBE_RETRY_MS 200
#define PROBE_MAX_TRIES 10

static volatile uint8_t mounted_addr;
static volatile bool uboot_ready;
static volatile bool wrong_device;
static bool probe_pending;
static int probe_tries;
static uint64_t next_probe_us;
static bool host_first_mode;
static uint64_t host_start_us;
static uint64_t last_status_us;

static uint8_t ep_in, ep_out, msc_itf;
static uint32_t cbw_tag = 1;
static volatile char pending_cmd;
static uint64_t mount_us;
static uint64_t unmounted_since_us;
static int inquiry_tries; /* > 0 while the post-mount INQUIRY loop is active */
static uint64_t next_inquiry_us;

static bool bot_cmd(uint8_t daddr, const uint8_t *cdb, uint8_t cdb_len, bool in, void *buf,
                    uint16_t len, uint32_t *got);

static CFG_TUSB_MEM_ALIGN uint8_t cfg_buf[512];
static CFG_TUSB_MEM_ALIGN uint8_t data_buf[512];
static CFG_TUSB_MEM_ALIGN msc_cbw_t cbw;
static CFG_TUSB_MEM_ALIGN msc_csw_t csw;

static void reboot_for_rekey(const char *why) {
    dlog("HOST: %s - rebooting Pico into forced USB_KEY mode", why);
    watchdog_hw->scratch[0] = G7P_REKEY_MAGIC;
    sleep_ms(100); /* let core 0 flush the log */
    watchdog_reboot(0, 0, 10);
    for (;;) tight_loop_contents();
}

static void reboot_host_retry(const char *why) {
    dlog("HOST: %s - rebooting Pico to retry host", why);
    sleep_ms(100);
    watchdog_reboot(0, 0, 10);
    for (;;) tight_loop_contents();
}

void g7p_pio_host_start(bool host_first) {
    pio_usb_configuration_t cfg = PIO_USB_DEFAULT_CONFIG;
    cfg.pin_dp = PIN_DP;
    /* PIO0 holds the recovery programs; give the host all of PIO1. */
    cfg.pio_tx_num = 1;
    cfg.pio_rx_num = 1;
    /* pio_usb claims tx_ch itself and panics if it is taken. */
    int ch = dma_claim_unused_channel(true);
    dma_channel_unclaim(ch);
    cfg.tx_ch = (uint8_t)ch;

    host_first_mode = host_first;
    mounted_addr = 0;
    uboot_ready = false;
    wrong_device = false;
    probe_pending = false;
    probe_tries = 0;
    inquiry_tries = 0;

    tuh_configure(HOST_RHPORT, TUH_CFGID_RPI_PIO_USB_CONFIGURATION, &cfg);
    tuh_init(HOST_RHPORT);

    host_start_us = last_status_us = unmounted_since_us = time_us_64();
}

bool g7p_pio_host_mounted(void) {
    return mounted_addr != 0;
}

bool g7p_host_uboot_ready(void) {
    return mounted_addr != 0 && uboot_ready;
}

bool g7p_host_bot(const uint8_t *cdb, uint8_t cdb_len, bool in, void *buf, uint16_t len,
                  uint32_t *got) {
    uint8_t daddr = mounted_addr;
    if (!daddr || !uboot_ready) return false;
    return bot_cmd(daddr, cdb, cdb_len, in, buf, len, got);
}

void tuh_mount_cb(uint8_t daddr) {
    dlog("HOST: device mounted, addr=%u (%.1f ms after host start)", daddr,
         (time_us_64() - host_start_us) / 1000.0);
    mounted_addr = daddr;
    mount_us = time_us_64();
    watchdog_hw->scratch[REATTACH_SCRATCH] = 0;
    uboot_ready = false;
    wrong_device = false;
    probe_pending = true;
    probe_tries = 0;
    next_probe_us = mount_us + 100 * 1000ull;
    jl_reset();
}

void tuh_umount_cb(uint8_t daddr) {
    dlog("HOST: device addr=%u detached (%.1f ms after mount)", daddr,
         (time_us_64() - mount_us) / 1000.0);
    mounted_addr = 0;
    uboot_ready = false;
    probe_pending = false;
    inquiry_tries = 0;
    unmounted_since_us = time_us_64();
    rgb(false, false, true);
}

/*--------------------------------------------------------------------+
 * Blocking bulk transfer, run from the core 1 loop (never from a callback)
 *--------------------------------------------------------------------*/

static volatile xfer_result_t xfer_result;
static volatile uint32_t xfer_actual;

static void xfer_done(tuh_xfer_t *x) {
    xfer_actual = x->actual_len;
    xfer_result = x->result;
}

static bool edpt_sync(uint8_t daddr, uint8_t ep, void *buf, uint16_t len, uint32_t *actual) {
    xfer_result = XFER_RESULT_INVALID;
    xfer_actual = 0;

    tuh_xfer_t x = {
        .daddr = daddr,
        .ep_addr = ep,
        .buflen = len,
        .buffer = buf,
        .complete_cb = xfer_done,
    };
    if (!tuh_edpt_xfer(&x)) {
        dlog("HOST: EP %02X submit failed", ep);
        return false;
    }

    uint64_t deadline = time_us_64() + XFER_TIMEOUT_MS * 1000ull;
    while (xfer_result == XFER_RESULT_INVALID) {
        tuh_task();
        if (mounted_addr != daddr) {
            dlog("HOST: EP %02X abandoned, device gone", ep);
            return false;
        }
        if (time_us_64() > deadline) {
            tuh_edpt_abort_xfer(daddr, ep);
            dlog("HOST: EP %02X timeout", ep);
            return false;
        }
    }

    if (actual) *actual = xfer_actual;
    if (xfer_result != XFER_RESULT_SUCCESS) {
        dlog("HOST: EP %02X result %d", ep, xfer_result);
        return false;
    }
    return true;
}

static bool ctrl_sync(uint8_t daddr, uint8_t type, uint8_t req, uint16_t value, uint16_t index,
                      void *buf, uint16_t len) {
    const tusb_control_request_t setup = {
        .bmRequestType = type,
        .bRequest = req,
        .wValue = value,
        .wIndex = index,
        .wLength = len,
    };
    xfer_result_t result = XFER_RESULT_INVALID;
    tuh_xfer_t x = {
        .daddr = daddr,
        .ep_addr = 0,
        .setup = &setup,
        .buffer = buf,
        .complete_cb = NULL, /* blocking */
        .user_data = (uintptr_t)&result,
    };
    if (!tuh_control_xfer(&x)) {
        dlog("HOST: control %02X/%02X submit failed", type, req);
        return false;
    }
    if (result != XFER_RESULT_SUCCESS) {
        dlog("HOST: control %02X/%02X result %d%s", type, req, result,
             result == XFER_RESULT_STALLED ? " (STALL)" : "");
        return false;
    }
    return true;
}

/* One Bulk-Only Transport command. len == 0 means no data stage. buf must be
 * word-aligned RAM. */
static bool bot_cmd(uint8_t daddr, const uint8_t *cdb, uint8_t cdb_len, bool in, void *buf,
                    uint16_t len, uint32_t *got) {
    memset(&cbw, 0, sizeof(cbw));
    cbw.signature = MSC_CBW_SIGNATURE;
    cbw.tag = cbw_tag++;
    cbw.total_bytes = len;
    cbw.dir = in ? TUSB_DIR_IN_MASK : 0;
    cbw.lun = 0;
    cbw.cmd_len = cdb_len;
    memcpy(cbw.command, cdb, cdb_len);

    if (!edpt_sync(daddr, ep_out, &cbw, sizeof(cbw), NULL)) {
        dlog("HOST: CBW not accepted");
        return false;
    }
    if (len && !edpt_sync(daddr, in ? ep_in : ep_out, buf, len, got)) return false;
    if (!edpt_sync(daddr, ep_in, &csw, sizeof(csw), NULL)) {
        dlog("HOST: no CSW");
        return false;
    }

    if (csw.signature != MSC_CSW_SIGNATURE || csw.tag != cbw.tag) {
        dlog("HOST: bad CSW sig=%08lx tag=%lu", (unsigned long)csw.signature,
             (unsigned long)csw.tag);
        return false;
    }
    if (csw.status != 0) {
        dlog("HOST: CSW status %u residue %lu", csw.status, (unsigned long)csw.data_residue);
        return false;
    }
    return true;
}

/*--------------------------------------------------------------------+
 * Descriptors + INQUIRY
 *--------------------------------------------------------------------*/

static void log_string(uint8_t daddr, const char *what, uint8_t idx) {
    if (!idx) return;
    uint16_t s[64];
    if (tuh_descriptor_get_string_sync(daddr, idx, 0x0409, s, sizeof(s)) != XFER_RESULT_SUCCESS) {
        dlog("  %s: <read failed>", what);
        return;
    }
    char a[64];
    int n = ((s[0] & 0xff) - 2) / 2;
    if (n < 0) n = 0;
    if (n > 63) n = 63;
    for (int i = 0; i < n; i++) a[i] = (s[1 + i] < 0x80) ? (char)s[1 + i] : '?';
    a[n] = 0;
    dlog("  %s: \"%s\"", what, a);
}

static bool probe_descriptors(uint8_t daddr) {
    tusb_desc_device_t dd;
    if (tuh_descriptor_get_device_sync(daddr, &dd, sizeof(dd)) != XFER_RESULT_SUCCESS) {
        dlog("HOST: device descriptor read failed");
        return false;
    }

    dlog("DEVICE DESCRIPTOR OK");
    dlog("  VID=%04X PID=%04X bcdDevice=%04X bcdUSB=%04X", dd.idVendor, dd.idProduct,
         dd.bcdDevice, dd.bcdUSB);
    dlog("  class=%02X/%02X/%02X ep0=%u configs=%u", dd.bDeviceClass, dd.bDeviceSubClass,
         dd.bDeviceProtocol, dd.bMaxPacketSize0, dd.bNumConfigurations);
    log_string(daddr, "manufacturer", dd.iManufacturer);
    log_string(daddr, "product", dd.iProduct);
    log_string(daddr, "serial", dd.iSerialNumber);

    if (dd.idVendor != G7P_UBOOT_VID || dd.idProduct != G7P_UBOOT_PID) {
        dlog("  not the BR23 UBOOT (%04X:%04X expected, got %04X:%04X)", G7P_UBOOT_VID,
             G7P_UBOOT_PID, dd.idVendor, dd.idProduct);
        wrong_device = true;
        return false;
    }

    if (tuh_descriptor_get_configuration_sync(daddr, 0, cfg_buf, 9) != XFER_RESULT_SUCCESS) {
        dlog("HOST: configuration descriptor read failed");
        return false;
    }
    uint16_t total = ((tusb_desc_configuration_t *)cfg_buf)->wTotalLength;
    if (total > sizeof(cfg_buf)) total = sizeof(cfg_buf);
    if (tuh_descriptor_get_configuration_sync(daddr, 0, cfg_buf, total) != XFER_RESULT_SUCCESS) {
        dlog("HOST: configuration descriptor (%u bytes) read failed", total);
        return false;
    }

    dlog("CONFIGURATION DESCRIPTOR (%u bytes), bConfigurationValue=%u", total,
         ((tusb_desc_configuration_t *)cfg_buf)->bConfigurationValue);
    ep_in = ep_out = 0;
    const tusb_desc_endpoint_t *bulk_in = NULL, *bulk_out = NULL;
    bool in_msc = false;

    for (uint16_t off = 0; off + 2 <= total && cfg_buf[off] >= 2; off += cfg_buf[off]) {
        const uint8_t *d = &cfg_buf[off];
        if (d[1] == TUSB_DESC_INTERFACE) {
            const tusb_desc_interface_t *itf = (const void *)d;
            dlog("  interface %u alt %u: class=%02X/%02X/%02X endpoints=%u",
                 itf->bInterfaceNumber, itf->bAlternateSetting, itf->bInterfaceClass,
                 itf->bInterfaceSubClass, itf->bInterfaceProtocol, itf->bNumEndpoints);
            in_msc = itf->bInterfaceClass == TUSB_CLASS_MSC;
            if (in_msc) msc_itf = itf->bInterfaceNumber;
        } else if (d[1] == TUSB_DESC_ENDPOINT) {
            const tusb_desc_endpoint_t *ep = (const void *)d;
            dlog("    endpoint %02X attr=%02X maxpacket=%u interval=%u", ep->bEndpointAddress,
                 ep->bmAttributes.xfer, tu_edpt_packet_size(ep), ep->bInterval);
            if (in_msc && ep->bmAttributes.xfer == TUSB_XFER_BULK) {
                if (tu_edpt_dir(ep->bEndpointAddress) == TUSB_DIR_IN) bulk_in = ep;
                else bulk_out = ep;
            }
        }
    }

    if (!bulk_in || !bulk_out) {
        dlog("HOST: no MSC bulk IN/OUT pair found");
        wrong_device = true;
        return false;
    }

    if (!tuh_edpt_open(daddr, bulk_out) || !tuh_edpt_open(daddr, bulk_in)) {
        dlog("HOST: opening bulk endpoints failed");
        return false;
    }
    ep_in = bulk_in->bEndpointAddress;
    ep_out = bulk_out->bEndpointAddress;
    dlog("HOST: MSC bulk OUT=%02X IN=%02X", ep_out, ep_in);
    return true;
}

static void trim_ascii_field(char *dst, const uint8_t *src, size_t n) {
    size_t len = n;
    while (len && (src[len - 1] == ' ' || src[len - 1] == 0)) len--;
    memcpy(dst, src, len);
    dst[len] = 0;
}

static bool probe_inquiry(uint8_t daddr) {
    static const uint8_t inquiry[6] = {0x12, 0, 0, 0, 36, 0};
    uint32_t got = 0;

    if (!bot_cmd(daddr, inquiry, sizeof(inquiry), true, data_buf, 36, &got) || got < 36) {
        dlog("INQUIRY failed (got %lu bytes)", (unsigned long)got);
        return false;
    }

    char vendor[9], product[17], rev[5];
    trim_ascii_field(vendor, &data_buf[8], 8);
    trim_ascii_field(product, &data_buf[16], 16);
    trim_ascii_field(rev, &data_buf[32], 4);
    dlog("INQUIRY OK: vendor=\"%s\" product=\"%s\" rev=\"%s\"", vendor, product, rev);

    if (strcmp(vendor, G7P_UBOOT_VENDOR) != 0 || strcmp(product, G7P_UBOOT_PRODUCT) != 0) {
        dlog("  not BR23 UBOOT1.00 (expected vendor=\"%s\" product=\"%s\")", G7P_UBOOT_VENDOR,
             G7P_UBOOT_PRODUCT);
        wrong_device = true;
        return false;
    }
    return true;
}

static void get_max_lun(uint8_t daddr) {
    static CFG_TUSB_MEM_ALIGN uint8_t lun;
    if (ctrl_sync(daddr, 0xA1, 0xFE, 0, msc_itf, &lun, 1)) dlog("GET MAX LUN: %u", lun);
}

/*--------------------------------------------------------------------+
 * Console commands (diagnostics)
 *--------------------------------------------------------------------*/

void g7p_pio_host_command(char c) {
    pending_cmd = c;
}

static void run_command(uint8_t daddr, char c) {
    static const uint8_t tur[6] = {0};
    uint32_t got = 0;

    switch (c) {
    case 'l':
        get_max_lun(daddr);
        break;
    case 'i':
        probe_inquiry(daddr);
        break;
    case 'u':
        dlog("TEST UNIT READY: %s",
             bot_cmd(daddr, tur, sizeof(tur), true, NULL, 0, NULL) ? "OK" : "failed");
        break;
    case 'c':
        dlog("SET_CONFIGURATION 1: %s",
             ctrl_sync(daddr, 0x00, TUSB_REQ_SET_CONFIGURATION, 1, 0, NULL, 0) ? "OK" : "failed");
        break;
    case 'r':
        dlog("BOT reset: %s",
             ctrl_sync(daddr, 0x21, 0xFF, 0, msc_itf, NULL, 0) ? "OK" : "failed");
        dlog("CLEAR_HALT IN: %s",
             ctrl_sync(daddr, 0x02, TUSB_REQ_CLEAR_FEATURE, 0, ep_in, NULL, 0) ? "OK" : "failed");
        dlog("CLEAR_HALT OUT: %s",
             ctrl_sync(daddr, 0x02, TUSB_REQ_CLEAR_FEATURE, 0, ep_out, NULL, 0) ? "OK" : "failed");
        break;
    case 'n':
        if (edpt_sync(daddr, ep_in, data_buf, 64, &got)) {
            dlog("IN %02X: %lu bytes, first %02X %02X %02X %02X", ep_in, (unsigned long)got,
                 data_buf[0], data_buf[1], data_buf[2], data_buf[3]);
        }
        break;
    case 'd':
        probe_descriptors(daddr);
        break;
    default:
        dlog("commands: l=GET MAX LUN  i=INQUIRY  u=TEST UNIT READY  c=SET_CONFIGURATION  "
             "r=BOT reset+clear halt  n=read IN once  d=descriptors");
        break;
    }
}

void g7p_pio_host_task(void) {
    tuh_task();

    uint8_t daddr = mounted_addr;
    uint64_t now = time_us_64();

    if (probe_pending && daddr && now >= next_probe_us) {
        if (probe_descriptors(daddr)) {
            probe_pending = false;
            inquiry_tries = INQUIRY_TRIES;
            next_inquiry_us = mount_us + FIRST_CBW_DELAY_MS * 1000ull;
            dlog("HOST: first CBW in %d ms", FIRST_CBW_DELAY_MS);
        } else if (wrong_device) {
            reboot_for_rekey("wrong USB device on host port");
        } else if (++probe_tries >= PROBE_MAX_TRIES) {
            reboot_for_rekey("descriptor probe failed repeatedly");
        } else {
            next_probe_us = now + PROBE_RETRY_MS * 1000ull;
            dlog("HOST: descriptor probe failed, retrying (%d/%d)", probe_tries,
                 PROBE_MAX_TRIES);
        }
    }

    if (inquiry_tries > 0 && daddr && now >= next_inquiry_us) {
        if (inquiry_tries == INQUIRY_TRIES) {
            get_max_lun(daddr);
        }
        inquiry_tries--;
        dlog("INQUIRY attempt %d (%.1f ms after mount)", INQUIRY_TRIES - inquiry_tries,
             (time_us_64() - mount_us) / 1000.0);
        if (probe_inquiry(daddr)) {
            inquiry_tries = 0;
            uboot_ready = true;
            rgb(false, true, false);
            dlog("UBOOT READY: BR23 UBOOT1.00 enumerated and answered INQUIRY.");
        } else if (!mounted_addr) {
            /* detached mid-attempt */
        } else if (wrong_device) {
            reboot_for_rekey("wrong INQUIRY identity");
        } else if (inquiry_tries == 0) {
            rgb(true, false, false);
            dlog("UBOOT: INQUIRY never accepted. Type h on the console for diagnostics.");
        } else {
            next_inquiry_us = time_us_64() + INQUIRY_RETRY_MS * 1000ull;
        }
    }

    g7p_proto_poll();

    char c = pending_cmd;
    if (c) {
        pending_cmd = 0;
        if (daddr && ((ep_in && ep_out))) {
            dlog("> %c", c);
            run_command(daddr, c);
        } else {
            dlog("> %c ignored: no UBOOT mounted", c);
        }
    }

    if (!daddr && now - unmounted_since_us > REATTACH_AFTER_MS * 1000ull) {
        /* Pico-PIO-USB inverts the pad input (GPIO_OVERRIDE_INVERT), so a
         * pulled-up D+ reads as 0 here. */
        bool pulled_up = true;
        for (int i = 0; i < 20 && pulled_up; i++) {
            pulled_up = !gpio_get(PIN_DP);
            busy_wait_us_32(100);
        }
        uint32_t n = watchdog_hw->scratch[REATTACH_SCRATCH];

        if (host_first_mode) {
            reboot_for_rekey("no BR23 UBOOT mounted in host-first mode");
        }
        if (n < REATTACH_MAX) {
            watchdog_hw->scratch[REATTACH_SCRATCH] = n + 1;
            reboot_host_retry("D+ state changed without a mounted UBOOT");
        }
        reboot_for_rekey("no BR23 UBOOT mounted after host retries");
    }

    if (!daddr && now - last_status_us > ATTACH_STATUS_MS * 1000ull) {
        dlog("HOST: no device mounted yet (%.1f s after host start)",
             (now - host_start_us) / 1e6);
        last_status_us = now;
    }
}
