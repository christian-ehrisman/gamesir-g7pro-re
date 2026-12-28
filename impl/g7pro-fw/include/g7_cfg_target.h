#ifndef G7_CFG_TARGET_H
#define G7_CFG_TARGET_H

#include <stdint.h>
#include "g7_hal.h"
#include "g7_input.h"

/* Workbench config + remap engine on the target (src/target/g7_cfg_target.c). */
void g7_cfg_init(void);              /* after g7_eeprom_boot_read() */
int g7_cfg_active(void);             /* 1 while a valid config drives the output */
/* app_core: requests, commit pages, remap.  Returns 1 if out was produced
 * (otherwise the caller runs the previous engine). */
int g7_cfg_tick(uint32_t now_ms, const g7_input_t *in, g7_output_t *out);
void g7_cfg_console(const char *args);

#endif
