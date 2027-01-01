#ifndef G7_POWER_TARGET_H
#define G7_POWER_TARGET_H

#include <stdint.h>

/* Target power glue (src/target/g7_power_target.c, notes/22). */

/* app_core, once before the loop: 5 V detect pin, boot wake-up source. */
void g7_power_boot(void);
/* app_core every loop: battery sampling, policy, the power-off sequence.
 * logical = accepted logical key mask, moved = this tick sent pointer/scroll
 * output.  Never returns once the sequence reaches the soft-off. */
void g7_power_tick(uint32_t now_ms, uint32_t logical, int moved);
/* A power-off sequence is running: stop sending reports. */
int g7_power_off_pending(void);
/* This boot was a wake by Home alone: the ring runs from the first tick (amber
 * while the power-on hold is pending), not only after guard-stable. */
int g7_power_led_early(void);
/* Wake source for the mode decision: G7_WK_HOME once Home was held to turn
 * on (a Home wake on USB also reads the 5 V bit), else the boot register. */
uint32_t g7_power_wake_eff(void);
/* app_main.c: a deliberate power-off is not an unstable boot (crash-loop
 * guard run counter back to 0). */
void g7_guard_clear_run(void);
/* 5 V present (USB or dock): PC03, stock "wire power param set". */
int g7_ext_power(void);
/* CDC `pwr ...` (log task). */
void g7_power_console(const char *args);

/* SDK side (src/sdk_bt/g7_softoff.c; stubs in g7_bt_emu.c). */
void g7_softoff_now(void);                  /* wake on Home / 5 V; never returns */
uint32_t g7_wkup_pending(void);             /* P3_WKUP_PND */
uint32_t g7_wkup_regs(void);                /* SRC | SUB<<8 | EN<<16 | EDGE<<24 */
/* PMU-mux ADC: sel 0 = VBG (bandgap), 5 = VBAT/4.  Average of n reads with
 * start delay `delay`; -1 on timeout. */
int g7_pmu_adc(uint32_t sel, uint32_t n, uint32_t delay);
/* VBAT in mV from the two raw readings (SDK adc_get_voltage scaling). */
uint32_t g7_vbat_from_raw(uint32_t vbat_raw, uint32_t vbg_raw);

#endif
