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

/* Low-level CDC open predicate in g7_cdc.c (must be checked before any USB
 * register access so the emulator never touches unmodeled USB MMIO). */
int g7_cdc_port_open(void);

#endif /* G7_USB_H */
