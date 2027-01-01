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

/* Clock divider CON[2:0] on the 24 MHz ADC source: 6 = /96 (250 kHz, the SDK
 * value, 74 us per conversion), 4 = /48, 3 = /24 (1 MHz, the SDK's unused
 * get_adc_div() target, 26 us), 2 = /12.  Only the trigger scan uses
 * g7_adc_trig_div (CDC `trig div`, `trig bench div`); PMU/VBAT reads keep the
 * SDK divider.  Trigger default 3 since 2027-01-01: same readings as 6 at rest
 * and at full press (notes/30, physical-compensation register), and the
 * trigger scan drops from ~1.8 to ~0.9 ms per loop pass. */
#define G7_ADC_DIV_SDK  6u
#define G7_ADC_DIV_TRIG 3u
#define G7_ADC_HZ_SDK   250000u     /* /96 at 24 MHz */
#define G7_ADC_HZ_TRIG  1000000u    /* /24 at 24 MHz */
u32 g7_adc_trig_div = G7_ADC_DIV_TRIG;
static u32 g7_adc_div_sdk = G7_ADC_DIV_SDK;

extern int clk_get(const char *name);

/* Smallest CON[2:0] code whose ADC clock is <= max_hz (SDK get_adc_div table). */
static u32 g7_adc_div_for(u32 src_hz, u32 max_hz)
{
    static const uint8_t div[8] = {1u, 6u, 12u, 24u, 48u, 72u, 96u, 128u};
    for (u32 c = 1u; c < 8u; c++) {
        if (src_hz / div[c] <= max_hz) {
            return c;
        }
    }
    return 7u;
}

/* The ADC runs from the lsb clock (clk_get("adc") == clk_get("lsb")); keep the
 * conversion clock the same if the lsb clock ever changes.  Called once by
 * app_core before the first trigger/PMU read; 24 MHz gives 6 and 3. */
void g7_adc_clock_init(void)
{
    u32 hz = (u32)clk_get("adc");
    if (hz == 0u || hz > 200000000u) {
        return;             /* keep the 24 MHz defaults */
    }
    g7_adc_div_sdk = g7_adc_div_for(hz, G7_ADC_HZ_SDK);
    g7_adc_trig_div = g7_adc_div_for(hz, G7_ADC_HZ_TRIG);
}

int g7_adc_read_dly(u32 ch, u32 delay)
{
    return g7_adc_conv(ch, delay, g7_adc_div_sdk);
}

int g7_adc_conv(u32 ch, u32 delay, u32 div)
{
    u32 con = (div & 0x7u)         /* clock divider */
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

int g7_adc_read_avg_trig(u32 ch, u32 n)
{
    u32 sum = 0, ok = 0;
    u32 div = g7_adc_trig_div;
    (void)g7_adc_conv(ch, g7_adc_delay, div);   /* discard: first sample after a mux switch */
    for (u32 i = 0; i < n; i++) {
        int v = g7_adc_conv(ch, g7_adc_delay, div);
        if (v >= 0) {
            sum += (u32)v;
            ok++;
        }
    }
    return ok ? (int)((sum + ok / 2u) / ok) : -1;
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
