#ifndef G7_TRIG_TARGET_H
#define G7_TRIG_TARGET_H

#include <stdint.h>

/* Target glue for the hall triggers (src/target/g7_trig_target.c). */
void g7_trig_init(void);              /* after g7_eeprom_boot_read() */
/* One app_core tick: ADC burst, pipeline, combos. Returns virtual key1
 * bits (12/13) to OR into the raw scan before debouncing. */
uint32_t g7_trig_tick(uint32_t key1_raw, uint32_t logical, uint32_t now_ms);
uint8_t g7_trig_hid(int k);           /* 0..255 HID axis, k 0 = LT, 1 = RT */
int g7_trig_calibrating(void);        /* 0 idle, 1 wait rest, 2 sweep */
/* on: 1/0, or -1 toggles; persists to EEPROM 0x1F80. Returns new state. */
int g7_trig_set_hair(int k, int on);
void g7_trig_console(const char *args);
void g7_trig_cal_touch(void);         /* reset the calibration stage timeout */

#endif
