#ifndef G7_USB_H
#define G7_USB_H

#include <stdint.h>

/* CDC-only USB device (debug log) bring-up + CDC transport wrappers.
 * The SDK-dependent side lives in src/sdk_usb/g7_usb.c and g7_cdc.c; this
 * header is safe to include from target C that does not pull SDK headers. */

extern volatile uint32_t g7_usb_started;
extern volatile uint32_t g7_usb_rc;
extern volatile uint32_t g7_usb_open_seen;

/* Bring up USB device 0 as a CDC ACM class device (VID 0x3537, PID 0x01AB).
 * Returns the SDK usb_device_mode() result (0 = ok). */
int g7_usb_start(void);

/* Attach the log RX wakeup callback (called from the USB interrupt when the
 * host sends data on CDC bulk OUT). */
void g7_usb_attach_cdc_rx(void (*cb)(void));

/* True once the host has opened the CDC port (DTR/RTS + cfg done) and a bus
 * reset has not closed it again. */
int g7_usb_port_open(void);

/* True when the CDC bulk IN endpoint is free for the next packet. */
int g7_usb_tx_ready(void);

/* CDC bulk read/write wrappers (return bytes moved, 0 on error/closed). */
uint32_t g7_usb_read(uint8_t *buf, uint32_t len);
uint32_t g7_usb_write(const uint8_t *buf, uint32_t len);

/* Console-health diagnostics (notes/18 "console jam"): raw CDC endpoint
 * status registers (call from the log task only), the CDC bmTransceiver
 * byte (0xFF = not registered), and SET_CONTROL_LINE_STATE / bus-reset
 * counters kept by g7_cdc.c. */
uint32_t g7_usb_txcsr(void);
uint32_t g7_usb_rxcsr(void);
uint32_t g7_usb_rxcount(void);
void g7_usb_rx_release(void);   /* flush a stuck received packet (log task) */
uint32_t g7_cdc_state(void);
extern volatile uint32_t g7_cdc_ctl_n, g7_cdc_ctl_last, g7_cdc_resets;

/* Low-level CDC open predicate in g7_cdc.c (must be checked before any USB
 * register access so the emulator never touches unmodeled USB MMIO). */
int g7_cdc_port_open(void);

/* Wired gamepad (switch in the middle, notes/24). app_core sets
 * g7_usb_want_hid; the log task calls g7_usb_service(), which re-enumerates
 * as HID + CDC (PID 0x01AD) or back to CDC only (PID 0x01AB). Boot always
 * enumerates CDC only. */
extern volatile uint32_t g7_usb_hid_on;
extern volatile uint32_t g7_usb_want_hid;
extern volatile uint32_t g7_usb_reenum_n;
void g7_usb_service(void);                  /* log task only */

/* src/sdk_usb/g7_usb_hid.c */
int g7_usb_hid_ready(void);                 /* the host opened the HID interface */
int g7_usb_hid_report(const uint8_t *rep, uint32_t len);   /* rep[0] = report ID; 0 = queued */
void g7_usb_hid_poll(void);                 /* task context: log what the IRQ side saw */
void g7_usb_hid_dump(void);                 /* CDC `usbhid` */

#endif /* G7_USB_H */
