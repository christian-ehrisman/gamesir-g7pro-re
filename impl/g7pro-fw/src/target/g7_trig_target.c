/* Hall triggers on the target: ADC sampling, calibration sources, hair
 * trigger toggles, the calibration procedure and the CDC `trig*` commands.
 * Pure processing lives in src/core/g7_trigger.c; see notes/13-hall-triggers.md.
 *
 * Runs from the app_core loop only (one 10 ms tick): each trigger is read as
 * a burst of 8 conversions (~0.5 ms) so the stock 8-sample mean costs no
 * latency at our 100 Hz scan. */
#include <stdint.h>
#include "g7_trigger.h"
#include "g7_trig_target.h"
#include "g7_adc.h"
#include "g7_eeprom.h"
#include "g7_keys.h"
#include "g7_action.h"
#include "g7_log.h"
#include "g7_stick_target.h"
#include "g7_led.h"
#include "g7_led_target.h"

extern unsigned long jiffies_msec(void);

#define G7_TRIG_ADC_LT     0x6u    /* AD_CH_PB3  */
#define G7_TRIG_ADC_RT     0x9u    /* AD_CH_PB10 */
#define G7_TRIG_BURST      8u
#define G7_TRIG_STOCK_LT   0x1740u /* factory record, read-only */
#define G7_TRIG_STOCK_RT   0x1760u

#define G7_TRIG_HOLD_MS    2000u   /* M + LT/RT: hair trigger toggle */
#define G7_TRIG_CAL_HOLD   2000u   /* View + Menu + M: calibration (all three down; 3 s was missed live) */
#define G7_TRIG_CAL_TMO    120000u /* restarted by every deeper press */
#define G7_TRIG_CAL_MIN_TRAVEL 800u

static g7_trigger_t g_trig[2];
static uint8_t g_trig_cfg[2][G7_TRIGGER_CFG_LEN];
static uint8_t g_trig_rec_flags;
static int16_t g_trig_raw[2];
static uint16_t g_stock_rest[2], g_stock_full[2];
static uint8_t g_stock_ok[2];

/* Calibration procedure state. */
static uint8_t g_cal_stage;        /* 0 idle, 1 wait rest, 2 sweep */
static uint32_t g_cal_t0;
static uint16_t g_cal_rest[2], g_cal_min[2];

volatile uint32_t g7_trig_ticks, g7_trig_adc_errs;

static void trig_apply_hair_flags(void)
{
    for (unsigned k = 0; k < 2; k++) {
        uint8_t f = (uint8_t)(k ? G7_TRIGREC_F_HAIR_R : G7_TRIGREC_F_HAIR_L);
        if (g_trig_rec_flags & f) {
            g_trig_cfg[k][G7_TRIGGER_CFG_HAIR] |= 0x80u;
        } else {
            g_trig_cfg[k][G7_TRIGGER_CFG_HAIR] &= 0x7Fu;
        }
    }
}

static int trig_save(void)
{
    g7_trigrec_t r;
    uint8_t page[G7_TRIGREC_SIZE];
    r.flags = g_trig_rec_flags;
    for (unsigned k = 0; k < 2; k++) {
        int ours = g_trig[k].cal_src == G7_TRIG_CAL_OURS;
        r.rest[k] = ours ? g_trig[k].cal_rest : 0u;
        r.full[k] = ours ? g_trig[k].cal_full : 0u;
    }
    g7_trigrec_encode(&r, page);
    int rc = g7_eeprom_write_page(G7_TRIGREC_ADDR, page, G7_TRIGREC_SIZE);
    g7_log("trig: saved record flags=0x%x rc=%d", (unsigned)r.flags, rc);
    return rc;
}

/* noinline: keep app_core's frame small (pi32emu has no p-code for large
 * [sp+imm] store forms; preflight emu run 2026-12-21). */
__attribute__((noinline)) void g7_trig_init(void)
{
    static uint8_t prof[G7_PROFILE_SIZE];
    (void)g7_profile_init_defaults(prof);
    for (unsigned k = 0; k < 2; k++) {
        for (unsigned i = 0; i < G7_TRIGGER_CFG_LEN; i++) {
            g_trig_cfg[k][i] =
                prof[G7_PROFILE_TRIG_BASE + G7_PROFILE_TRIG_STRIDE * k + i];
        }
        g7_trigger_init(&g_trig[k]);
    }

    /* Stock factory calibration (never written by us). */
    for (unsigned k = 0; k < 2; k++) {
        uint8_t rec[6];
        uint16_t addr = k ? G7_TRIG_STOCK_RT : G7_TRIG_STOCK_LT;
        if (g7_eeprom_read(addr, rec, sizeof(rec)) == 0 &&
            g7_trigger_parse_stock_cal(rec, &g_stock_rest[k],
                                       &g_stock_full[k]) == 0) {
            g_stock_ok[k] = 1;
            (void)g7_trigger_set_cal(&g_trig[k], g_stock_rest[k],
                                     g_stock_full[k], G7_TRIG_CAL_STOCK);
        }
    }

    /* Our record: calibration override + hair-trigger toggles. */
    uint8_t page[G7_TRIGREC_SIZE];
    g7_trigrec_t r;
    int rc = -9;
    if (g7_eeprom_read(G7_TRIGREC_ADDR, page, sizeof(page)) == 0) {
        rc = g7_trigrec_decode(page, &r);
    }
    if (rc == 1) {
        g_trig_rec_flags = (uint8_t)(r.flags & (G7_TRIGREC_F_HAIR_L |
                                                G7_TRIGREC_F_HAIR_R |
                                                G7_TRIGREC_F_CAL));
        if (r.flags & G7_TRIGREC_F_CAL) {
            for (unsigned k = 0; k < 2; k++) {
                (void)g7_trigger_set_cal(&g_trig[k], r.rest[k], r.full[k],
                                         G7_TRIG_CAL_OURS);
            }
        }
    }
    trig_apply_hair_flags();
    g7_log("trig: cal LT src=%u %u/%u RT src=%u %u/%u stock=%u%u rec=%d hair=0x%x",
           (unsigned)g_trig[0].cal_src, (unsigned)g_trig[0].cal_rest,
           (unsigned)g_trig[0].cal_full, (unsigned)g_trig[1].cal_src,
           (unsigned)g_trig[1].cal_rest, (unsigned)g_trig[1].cal_full,
           (unsigned)g_stock_ok[0], (unsigned)g_stock_ok[1], rc,
           (unsigned)(g_trig_rec_flags & 3u));
}

static void cal_finish(int save)
{
    /* Forgiving: each trigger is saved on its own if it travelled far
     * enough; one that was missed keeps its previous calibration. */
    int saved = 0;
    g7_stick_cal_end(save);
    for (unsigned k = 0; save && k < 2; k++) {
        if (g_cal_rest[k] >= g_cal_min[k] + G7_TRIG_CAL_MIN_TRAVEL &&
            g7_trigger_set_cal(&g_trig[k], g_cal_rest[k], g_cal_min[k],
                               G7_TRIG_CAL_OURS) == 0) {
            saved |= 1 << k;
        }
    }
    if (saved) {
        g_trig_rec_flags |= G7_TRIGREC_F_CAL;
        (void)trig_save();       /* stores both triggers' current cal */
    }
    g7_log("trigcal: %s LT %u/%u %s RT %u/%u %s", save ? "done" : "aborted",
           (unsigned)g_cal_rest[0], (unsigned)g_cal_min[0],
           (saved & 1) ? "saved" : "kept-old",
           (unsigned)g_cal_rest[1], (unsigned)g_cal_min[1],
           (saved & 2) ? "saved" : "kept-old");
    g_cal_stage = 0;
    /* Ring: 3 white blinks = both triggers saved; 3 amber = aborted or a
     * trigger kept its old calibration. */
    g7_led_event_now((save && saved == 3) ? G7_LED_EV_OK : G7_LED_EV_WARN,
                     G7_LED_ALL, (uint32_t)jiffies_msec());
}

/* Stick sweep progress also counts as activity for the stage timeout. */
void g7_trig_cal_touch(void)
{
    g_cal_t0 = (uint32_t)jiffies_msec();
}

static void cal_step(uint32_t now)
{
    if (g_cal_stage == 0u) {
        for (unsigned k = 0; k < 2; k++) {
            g_cal_rest[k] = g_cal_min[k] = 0;
        }
        g_cal_stage = 1;
        g_cal_t0 = now;
        g7_stick_cal_begin();
        g7_log("trigcal: hands off both triggers and both sticks, then press A");
    } else if (g_cal_stage == 1u) {
        for (unsigned k = 0; k < 2; k++) {
            g_cal_rest[k] = g_cal_min[k] = g_trig[k].value;
        }
        g_cal_stage = 2;
        g_cal_t0 = now;
        g7_stick_cal_rest();
        g7_log("trigcal: now press both triggers fully 3x and circle both");
        g7_log("trigcal: sticks around the edge 3x, then A. rest LT %u RT %u",
               (unsigned)g_cal_rest[0], (unsigned)g_cal_rest[1]);
    } else {
        cal_finish(1);
    }
}

int g7_trig_calibrating(void)
{
    return (int)g_cal_stage;
}

__attribute__((noinline))
uint32_t g7_trig_tick(uint32_t key1_raw, uint32_t logical, uint32_t now_ms)
{
    static const uint8_t ch[2] = {G7_TRIG_ADC_LT, G7_TRIG_ADC_RT};
    static const uint32_t endstop[2] = {G7_KEY1_ENDSTOP1, G7_KEY1_ENDSTOP2};
    uint32_t vbits = 0;

    g7_trig_ticks++;
    for (unsigned k = 0; k < 2 && !g7_adc_dead; k++) {
        int raw = g7_adc_read_avg_trig(ch[k], G7_TRIG_BURST);
        g_trig_raw[k] = (int16_t)raw;
        if (raw < 0) {
            g7_trig_adc_errs++;
            continue;
        }
        (void)g7_trigger_feed_ms(&g_trig[k], g7_trigger_transform((uint16_t)raw), now_ms);
    }
    g7_trigger_common_mode(&g_trig[0], &g_trig[1], now_ms);
    for (unsigned k = 0; k < 2; k++) {
        uint16_t out = g7_trigger_output(&g_trig[k], g_trig_cfg[k],
                                         (key1_raw & endstop[k]) != 0u);
        if (out != 0u) {
            vbits |= k ? G7_KEY1_TRIGGER2 : G7_KEY1_TRIGGER1;
        }
    }

    /* Calibration sweep + A to advance (edge) + timeout. */
    static uint32_t prev_logical;
    uint32_t a = G7_ID_BIT(G7_ID_A);
    if (g_cal_stage == 2u) {
        for (unsigned k = 0; k < 2; k++) {
            if (g_trig[k].value < g_cal_min[k]) {
                g_cal_min[k] = g_trig[k].value;
                g_cal_t0 = now_ms;
            }
        }
    }
    if (g_cal_stage && (logical & a) && !(prev_logical & a)) {
        cal_step(now_ms);
    } else if (g_cal_stage && (uint32_t)(now_ms - g_cal_t0) >= G7_TRIG_CAL_TMO) {
        cal_finish(0);
    }
    prev_logical = logical;

    /* Long-press combos on raw key1 (M is bit22, not a logical ID). */
    static uint32_t hold_t0[3];
    static uint8_t hold_done[3];
    static uint8_t hold_on[3];
    const uint32_t m = G7_KEY1_M;
    int want[3];
    want[0] = (key1_raw & m) &&                                  /* M + LT */
              (g_trig[0].lin >= 900u || (key1_raw & G7_KEY1_ENDSTOP1));
    want[1] = (key1_raw & m) &&                                  /* M + RT */
              (g_trig[1].lin >= 900u || (key1_raw & G7_KEY1_ENDSTOP2));
    want[2] = (key1_raw & (m | G7_KEY1_SHARE | G7_KEY1_OPTIONS)) ==
              (m | G7_KEY1_SHARE | G7_KEY1_OPTIONS);             /* M+View+Menu */
    for (unsigned c = 0; c < 3; c++) {
        if (!want[c]) {
            hold_on[c] = 0;
            hold_done[c] = 0;
            continue;
        }
        /* Explicit flag, not a 0 sentinel: `now_ms | 1` put the start 1 ms in
         * the future for even now_ms and the unsigned elapsed time wrapped,
         * so ~half the presses fired at once (found 2026-12-22, notes/16). */
        if (!hold_on[c]) {
            hold_on[c] = 1;
            hold_t0[c] = now_ms;
        }
        uint32_t need = c < 2u ? G7_TRIG_HOLD_MS : G7_TRIG_CAL_HOLD;
        if (hold_done[c] || (uint32_t)(now_ms - hold_t0[c]) < need) {
            continue;
        }
        hold_done[c] = 1;
        if (c < 2u && !g_cal_stage) {
            int on = g7_trig_set_hair((int)c, -1);
            /* Ring: that trigger's side, solid white = on, amber = off. */
            g7_led_event_now(on ? G7_LED_EV_ON : G7_LED_EV_OFF,
                             c ? G7_LED_RIGHT : G7_LED_LEFT, now_ms);
        } else if (c == 2u && !g_cal_stage) {
            cal_step(now_ms);
        }
    }
    return vbits;
}

__attribute__((noinline)) uint8_t g7_trig_hid(int k)
{
    if (g_cal_stage) {
        return 0;
    }
    return (uint8_t)(((uint32_t)g_trig[k ? 1 : 0].out * 255u + 511u) / 1023u);
}

int g7_trig_set_hair(int k, int on)
{
    uint8_t f = (uint8_t)(k ? G7_TRIGREC_F_HAIR_R : G7_TRIGREC_F_HAIR_L);
    int cur = (g_trig_rec_flags & f) != 0;
    int want = on < 0 ? !cur : on != 0;
    if (want) {
        g_trig_rec_flags |= f;
    } else {
        g_trig_rec_flags &= (uint8_t)~f;
    }
    trig_apply_hair_flags();
    g7_log("trig: %s hair trigger %s (mode %u, press %u%% release %u%%)",
           k ? "RT" : "LT", want ? "ON" : "off",
           (unsigned)(g_trig_cfg[k][G7_TRIGGER_CFG_HAIR] & 0x7Fu),
           (unsigned)g_trig_cfg[k][G7_TRIGGER_CFG_HAIR_PRESS],
           (unsigned)(100u - g_trig_cfg[k][G7_TRIGGER_CFG_HAIR_RELEASE]));
    if (want != cur) {
        (void)trig_save();
    }
    return want;
}

static void trig_show(void)
{
    for (unsigned k = 0; k < 2; k++) {
        const g7_trigger_t *t = &g_trig[k];
        g7_log("trig %s: raw=%d v=%u rest=%u full=%u lin=%u out=%u hid=%u",
               k ? "RT" : "LT", (int)g_trig_raw[k], (unsigned)t->value,
               (unsigned)t->rest, (unsigned)t->full, (unsigned)t->lin,
               (unsigned)t->out, (unsigned)g7_trig_hid((int)k));
        g7_log("trig %s: cal=%u (%u/%u) hair=0x%02x rezero=%u",
               k ? "RT" : "LT", (unsigned)t->cal_src, (unsigned)t->cal_rest,
               (unsigned)t->cal_full,
               (unsigned)g_trig_cfg[k][G7_TRIGGER_CFG_HAIR],
               (unsigned)t->rezeros);
    }
    g7_log("trig: ticks=%u adc_errs=%u adc_to=%u adc_dead=%u cal_stage=%u",
           (unsigned)g7_trig_ticks, (unsigned)g7_trig_adc_errs,
           (unsigned)g7_adc_timeouts, (unsigned)g7_adc_dead,
           (unsigned)g_cal_stage);
}

void g7_trig_console(const char *args)
{
    const char *p = args;
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    if (*p == '\0') {
        trig_show();
    } else if ((p[0] == 'h' && p[1] == 'a' && p[2] == 'i' && p[3] == 'r')) {
        /* trig hair <l|r> <0|1> */
        p += 4;
        while (*p == ' ') {
            p++;
        }
        int k = (*p == 'r' || *p == 'R') ? 1 : 0;
        p++;
        while (*p == ' ') {
            p++;
        }
        (void)g7_trig_set_hair(k, *p == '1' ? 1 : (*p == '0' ? 0 : -1));
    } else if (p[0] == 'c' && p[1] == 'a' && p[2] == 'l') {
        /* trig cal [next|abort|clear] */
        p += 3;
        while (*p == ' ') {
            p++;
        }
        if (*p == 'a') {
            if (g_cal_stage) {
                cal_finish(0);
            }
        } else if (*p == 'c') {
            for (unsigned k = 0; k < 2; k++) {
                if (g_stock_ok[k]) {
                    (void)g7_trigger_set_cal(&g_trig[k], g_stock_rest[k],
                                             g_stock_full[k], G7_TRIG_CAL_STOCK);
                } else {
                    g_trig[k].cal_src = G7_TRIG_CAL_AUTO;
                }
            }
            g_trig_rec_flags &= (uint8_t)~G7_TRIGREC_F_CAL;
            (void)trig_save();
            g7_log("trigcal: cleared, back to factory/auto calibration");
        } else {
            cal_step((uint32_t)jiffies_msec());   /* start / next */
        }
    } else {
        g7_log("trig: usage: trig | trig hair <l|r> [0|1] | trig cal [next|abort|clear]"
               " | trig probe [pa6 0|1] | trig bench");
    }
}
