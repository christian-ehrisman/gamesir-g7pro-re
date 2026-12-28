#ifndef G7_RUMBLE_TARGET_H
#define G7_RUMBLE_TARGET_H

#include <stdint.h>

/* Target rumble glue (src/target/g7_rumble_target.c). */

/* app_core, once before the loop: MCPWM motors, all off. */
void g7_rumble_boot(void);
/* app_core every loop: host requests, CDC tests, link/power stop. */
void g7_rumble_tick(uint32_t now_ms);
/* Output report 3 payload (after the report ID) from the BT task. */
void g7_rumble_post(const uint8_t *d, unsigned n);
/* Power-off: motors off, timers closed, pins low. */
void g7_rumble_power_off(void);
/* CDC `rumble ...` (log task). */
void g7_rumble_console(const char *args);

#endif
