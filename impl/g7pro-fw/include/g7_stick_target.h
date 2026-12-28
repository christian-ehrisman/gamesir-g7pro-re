#ifndef G7_STICK_TARGET_H
#define G7_STICK_TARGET_H

#include <stdint.h>

/* Target glue for the hjc723 sticks (src/target/g7_stick_target.c):
 * UART2 RX on PA3 into a DMA ring, parsed in the IRQ20 handler. */
/* app_core loop: open, baud, per-axis means and processing; key1_raw for
 * the L3/R3 clicks. */
void g7_stick_tick(uint32_t key1_raw, uint32_t now_ms);
/* Processed axes -32767..32767: 0 lx, 1 ly (up +), 2 rx, 3 ry (up +). */
int16_t g7_stick_out(int axis);
/* Latest per-axis mean of the raw 15-bit values (0 if no data yet). */
uint16_t g7_stick_raw(int axis);
int g7_stick_ok(void);                /* 1 once all four axes stream */
void g7_stick_power_off(void);        /* power-off: UART2 off, PA6 low */
void g7_stick_console(const char *args);
void g7_stick_init(void);             /* after g7_eeprom_boot_read(): record */
/* Calibration capture, driven by the trigger calibration stages. */
void g7_stick_cal_begin(void);        /* stage 1: average the rest */
void g7_stick_cal_rest(void);         /* stage 2: sweep min/max */
void g7_stick_cal_end(int save);      /* save (if every axis valid) / abort */

#endif
