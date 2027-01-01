/* Soft power-off and battery voltage through the SDK's PMU helpers (cpu.a).
 *
 * Wake-up sources follow stock v2.55's wakeup_param (XIP 0x1E2D930,
 * notes/22): Home = PB11, pull-up, falling edge; 5 V detect = PC03 rising
 * (USB or dock plugged in).  Stock also wakes on PC03 falling and on USB D+;
 * we leave those out (unplugging should not turn the pad on).  Stock's SDK
 * predates the port record's filter_enable byte; this SDK's struct has it.
 *
 * VBAT: the ADC's PMU mux channel (AD_CH_VBAT = 1/4 VBAT), scaled by the
 * bandgap reading and its efuse trim exactly as the SDK's adc_get_voltage()
 * (cpu/br23/adc_api.c); stock reads the same channel (0x50000F). */
#include "system/includes.h"
#include "asm/power_interface.h"
#include "asm/power/p33.h"
#include "asm/adc_api.h"
#include "asm/efuse.h"

#include "g7_adc.h"
#include "g7_power_target.h"

extern void adc_pmu_detect_en(u32 ch);
extern void adc_pmu_ch_select(u32 ch);

static const struct port_wakeup g7_wk_home = {
    .pullup_down_enable = 1,
    .edge               = FALLING_EDGE,
    .attribute          = BLUETOOTH_RESUME,
    .iomap              = IO_PORTB_11,
    .filter_enable      = 0,
};

static const struct port_wakeup g7_wk_5v = {
    .pullup_down_enable = 0,
    .edge               = RISING_EDGE,
    .attribute          = BLUETOOTH_RESUME,
    .iomap              = IO_PORTC_03,
    .filter_enable      = 0,
};

static const struct wakeup_param g7_wk = {
    .port[1] = &g7_wk_home,
    .port[2] = &g7_wk_5v,
};

/* The library's soft-off (__hw_enter_soft_poweroff, __hw_wakeup_source,
 * power_set_soft_poweroff) calls these from the SDK's cpu/br23/charge.c
 * (Apache-2.0), copied as built with TCFG_CHARGE_ENABLE 0: the chip's own
 * charger is unused (stock and the C2 charge through an external IC), so
 * the shadow registers start at 0 as they do there without charge_init(). */
static volatile u8 g7_chg_con0, g7_chg_con1, g7_chg_con2, g7_chg_wkup;

void chg_reg_set(u8 addr, u8 start, u8 len, u8 data)
{
    switch (addr) {
    case P3_CHG_CON0:
        SFR(g7_chg_con0, start, len, data);
        p33_tx_1byte(P3_CHG_CON0, g7_chg_con0);
        break;
    case P3_CHG_CON1:
        SFR(g7_chg_con1, start, len, data);
        p33_tx_1byte(P3_CHG_CON1, g7_chg_con1);
        break;
    case P3_CHG_CON2:
        SFR(g7_chg_con2, start, len, data);
        p33_tx_1byte(P3_CHG_CON2, g7_chg_con2);
        break;
    case P3_CHG_WKUP:
        SFR(g7_chg_wkup, start, len, data);
        p33_tx_1byte(P3_CHG_WKUP, g7_chg_wkup);
        break;
    default:
        break;
    }
}

bool charge_check_wakeup_is_set_ok(void)
{
    return TRUE;
}

void g7_softoff_now(void)
{
    power_wakeup_init(&g7_wk);
    /* Wake-up pending flags latched while the pad was on (Home's release
     * bounce on its wake pin) wake it straight back up: clear them last
     * (C2 open firmware, gp_power.c). */
    p33_tx_1byte(P3_WKUP_CPND, 0xff);
    power_set_soft_poweroff();
}

u32 g7_wkup_pending(void)
{
    return p33_rx_1byte(P3_WKUP_PND);
}

/* Diagnostics: P3_WKUP_SRC | P3_WKUP_SUB << 8 | P3_WKUP_EN << 16 | P3_WKUP_EDGE << 24. */
u32 g7_wkup_regs(void)
{
    return (u32)p33_rx_1byte(P3_WKUP_SRC) | (u32)p33_rx_1byte(P3_WKUP_SUB) << 8 |
           (u32)p33_rx_1byte(P3_WKUP_EN) << 16 | (u32)p33_rx_1byte(P3_WKUP_EDGE) << 24;
}

#define G7_VBG_CENTER_MV  1168u     /* adc_api.c CENTER */

/* app_core only (the ADC is shared with the trigger scan in that task). */
int g7_pmu_adc(u32 sel, u32 n, u32 delay)
{
    adc_pmu_detect_en(1);
    adc_pmu_ch_select(sel);
    int v = g7_adc_read_avg_dly(AD_CH_MUX, n, delay);
    adc_pmu_ch_select(AD_CH_WVDD >> 20);   /* the SDK's resting selection (adc_isr) */
    return v;
}

u32 g7_vbat_from_raw(u32 vb, u32 vbg)
{
    if (vbg == 0u) {
        return 0;
    }
    u32 trim = get_vbg_trim();
    u32 t5 = trim & 0x1Fu;
    /* CENTER -/+ trim * 3.2 mV, in 0.1 mV to stay integer. */
    u32 ref10 = (trim & (1u << 5)) ? G7_VBG_CENTER_MV * 10u - t5 * 32u
                                   : G7_VBG_CENTER_MV * 10u + t5 * 32u;
    /* VBAT = 4 * raw * ref / vbg */
    return (vb * ref10 * 4u / vbg + 5u) / 10u;
}
