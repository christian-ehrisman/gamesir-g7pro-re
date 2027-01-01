#ifndef G7_ADC_H
#define G7_ADC_H

#include <stdint.h>

/* Polled 10-bit SAR-ADC conversion on channel `ch` (AD_CH_PB3 = 6,
 * AD_CH_PB10 = 9, ...). Returns 0..1023 or -1 on timeout. Must not run
 * concurrently with another ADC user. */
int g7_adc_read(uint32_t ch);
/* Average of n conversions (timeouts skipped); -1 when all time out. */
int g7_adc_read_avg(uint32_t ch, uint32_t n);
/* Same with an explicit start delay CON[15:12] (the SDK uses 0xF; the PMU
 * mux channel, VBAT/VBG, is read with it). */
int g7_adc_read_dly(uint32_t ch, uint32_t delay);
int g7_adc_read_avg_dly(uint32_t ch, uint32_t n, uint32_t delay);

/* One conversion with an explicit clock divider CON[2:0] (6 = SDK /96). */
int g7_adc_conv(uint32_t ch, uint32_t delay, uint32_t div);
/* Trigger-scan average: g7_adc_delay start delay, g7_adc_trig_div divider. */
int g7_adc_read_avg_trig(uint32_t ch, uint32_t n);
extern uint32_t g7_adc_trig_div;
extern uint32_t g7_adc_timeouts;
extern uint32_t g7_adc_delay;
extern uint32_t g7_adc_dead;
void g7_adc_revive(void);
/* Derive the ADC clock dividers from clk_get("adc") (boot, app_core). */
void g7_adc_clock_init(void);

#endif
