/* dongle.h: custom firmware for the G7 Pro's USB receiver (notes/19).
 * Derived from c2-open-firmware's boards/dongle (Apache-2.0). */
#ifndef DONGLE_H
#define DONGLE_H

#include "typedef.h"
#include "system/event.h"

#define DG_STABLE_MS        10000           /* uptime that clears the crash-loop guard */

/* board_dongle.c */
extern u8 dg_boot_count, dg_boot_rst_src;
void dg_enter_bootloader(void);             /* the JieLi USB bootloader; doesn't return */
void dg_guard_stable(void);
void dg_crumb(int n);
void dg_checkpoint(int n);
void dg_led(int on);

/* dg_main.c */
u32 dg_us(void);                            /* microseconds since start-up */

/* dg_bt.c */
void dg_bt_init(void);
int dg_bt_event(struct sys_event *e);
int dg_bt_command(const char *cmd);
void dg_bt_pair_start(void);                /* app task */
void dg_bt_output(u8 id, const u8 *data, u16 len);   /* host -> controller (any context; copies) */
void dg_bt_output_dump(void);
enum { DG_BT_IDLE, DG_BT_CONNECTED, DG_BT_PAIRING };
u8 dg_bt_state(void);

/* dg_usb.c */
int dg_usb_event(struct sys_event *e);
void dg_usb_report(const u8 *rep, u16 len); /* a controller report: id, then its bytes (BT task) */
void dg_usb_neutral(void);                  /* the controller is gone: release everything */
void dg_usb_dump(void);
void dg_lk_save(u8 *addr);
void dg_lk_restore(u8 *addr);
void dg_lk_forget(void);                    /* dg_lk.c: our copy of the pairing key */
int dg_usb_configured(void);                /* a host has set the device up (now) */
extern volatile u32 dg_usb_sent, dg_usb_replaced, dg_usb_flushed, dg_usb_refused, dg_usb_qdrop;
extern volatile u32 dg_wait_n, dg_wait_sum, dg_wait_max;   /* BT -> USB endpoint, us */

#endif
