/* Minimal polled SAR-ADC reads for the hall triggers (and diagnostics).
 *
 * JL_ADC @ 0x1e3100: CON +0, RES +4 (br23.h JL_ADC_TypeDef).  Stock helper
 * 0x1e08158 writes CON = (ch << 8 & 0xF00) | 0x6E and then ORs BIT(4) (en)
 * and BIT(6) (kick); 0x6E = div 0b110 (1..3) | BIT(3) | BIT(5) (irq en) |
 * BIT(6).  We poll instead of using the IRQ (SDK adc_init/adc_isr are never
 * started in this firmware), so BIT(5) stays clear: conversion done is
 * BIT(7) (pending), cleared by writing BIT(6), as in SDK _adc_init().
 *
 * Start delay CON[15:12]: the SDK uses 0xF (556 us per conversion measured
 * live); 0 gives 59 us with identical readings on PB3 (`trig bench`,
 * 2026-12-21), so 0 is the default.  Each conversion runs with interrupts
 * off so the app_core trigger scan and the CDC `trig` probe (log task) never
 * interleave on the single ADC. */
#include "g7_adc.h"

typedef uint32_t u32;

extern void local_irq_disable(void);
extern void local_irq_enable(void);

#define G7_ADC_CON  (*(volatile u32 *)0x001E3100u)
#define G7_ADC_RES  (*(volatile u32 *)0x001E3104u)

u32 g7_adc_timeouts;
u32 g7_adc_delay;   /* CON[15:12] start delay (x8 ADC clocks), default 0 */
/* After 8 consecutive timeouts (no ADC, e.g. pi32emu) reads fail fast so
 * the per-tick trigger scan cannot stall app_core; g7_adc_revive() retries. */
u32 g7_adc_dead;
static u32 g7_adc_miss;

void g7_adc_revive(void)
{
    g7_adc_dead = 0;
    g7_adc_miss = 0;
}

int g7_adc_read(u32 ch)
{
    return g7_adc_read_dly(ch, g7_adc_delay);
}

int g7_adc_read_dly(u32 ch, u32 delay)
{
    u32 con = 0x6u                 /* clock divider (SDK "div 96") */
            | (1u << 3)
            | ((delay & 0xFu) << 12)
            | ((ch & 0xFu) << 8);
    int r = -1;
    if (g7_adc_dead) {
        return -1;
    }
    local_irq_disable();
    G7_ADC_CON = 0;
    G7_ADC_CON = con;
    G7_ADC_CON |= (1u << 4);       /* enable */
    G7_ADC_CON |= (1u << 6);       /* kick */
    for (u32 i = 0; i < 8000u; i++) {
        if (G7_ADC_CON & (1u << 7)) {
            r = (int)(G7_ADC_RES & 0x3FFu);
            G7_ADC_CON |= (1u << 6);   /* clear pending */
            break;
        }
    }
    G7_ADC_CON = 0;
    local_irq_enable();
    if (r < 0) {
        g7_adc_timeouts++;
        if (++g7_adc_miss >= 8u) {
            g7_adc_dead = 1;
        }
    } else {
        g7_adc_miss = 0;
    }
    return r;
}

int g7_adc_read_avg(u32 ch, u32 n)
{
    return g7_adc_read_avg_dly(ch, n, g7_adc_delay);
}

int g7_adc_read_avg_dly(u32 ch, u32 n, u32 delay)
{
    u32 sum = 0, ok = 0;
    (void)g7_adc_read_dly(ch, delay);   /* discard: first sample after a mux switch */
    for (u32 i = 0; i < n; i++) {
        int v = g7_adc_read_dly(ch, delay);
        if (v >= 0) {
            sum += (u32)v;
            ok++;
        }
    }
    return ok ? (int)((sum + ok / 2u) / ok) : -1;
}
