/* Power-off, wake-up and battery on the target (notes/22).
 *
 * Policy: src/core/g7_power.c (host-tested).  This unit feeds it from the
 * app_core loop and runs the power-off sequence, after the GameSir C2 open
 * firmware's gp_power.c (Apache-2.0, same chip family; its board values are
 * not used, the C2 is a different pad):
 *  1. reports stop, LEDs dark, BT halted: link dropped, no page, no scan;
 *  2. wait for the link to go down (disconnect re-sent every 200 ms) or
 *     OFF_DISCONNECT_MS; the host otherwise shows the pad as connected until
 *     its supervision timeout;
 *  3. OFF_SETTLE_MS more (going off with the link still up left wake-up
 *     pending flags set on the C2), then IMU power-down, stick chip unpowered,
 *     LEDs and the status LED off, wake-up on Home / 5 V, soft-off.
 * Battery: VBG and VBAT/4 on alternate ticks every BAT_PERIOD_MS, so a tick
 * holds the ADC (IRQs off per conversion) for at most BAT_READS + 1 samples. */
#include <stdint.h>
#include "g7_power.h"
#include "g7_power_target.h"
#include "g7_hostsel.h"
#include "g7_mode.h"

extern g7_modesw_t g7_sw;            /* app_main.c: mode switch */
#include "g7_rumble_target.h"
#include "g7_bt.h"
#include "g7_log.h"
#include "g7_led.h"
#include "g7_led_target.h"
#include "g7_imu_target.h"
#include "g7_stick_target.h"
#include "g7_trig_target.h"
#include "g7_usb.h"
#include "g7_keys.h"
#include "g7_board.h"

typedef uint32_t u32;
typedef uint8_t u8;

extern void os_time_dly(int ticks);
extern unsigned long jiffies_msec(void);

#define PORTC_REG(o)      (*(volatile u32 *)(0x001E5080u + (o)))
#define PORT_IN           0x04u
#define PORT_DIR          0x08u
#define PORT_DIE          0x0Cu
#define PORT_PU           0x10u
#define PORT_PD           0x14u
#define PC3               (1u << 3)

#define OFF_DISCONNECT_MS 1500u     /* give up on a clean disconnect */
#define OFF_RESEND_MS     200u
#define OFF_SETTLE_MS     1000u
#define BAT_PERIOD_MS     2000u     /* VBG, then VBAT one tick later */
#define BAT_READS         4u
#define STICK_ACTIVE      8000      /* of 32767: ~25 % deflection */
#define TRIG_ACTIVE       25u       /* of 255 */

static g7_power_t g_pw;
static u8 g_ready;
static u8 g_bat_phase;              /* 0 wait, 1 VBAT due, 2 LDO5V due */
static u32 g_bat_t;
static u32 g_bat_n;
volatile u32 g7_vbg_raw, g7_vbat_raw, g7_ldo5v_raw, g7_vbat_mv_last;

/* History for the battery-vs-USB question (notes/22): the pad keeps running
 * on battery when USB is unplugged, so a replug shows what VBAT read off USB. */
#define HIST_N        32u
#define HIST_EVERY_MS 10000u
static struct { uint16_t t_s, vbg, vbat, ldo, mv; uint8_t ext; } g_hist[HIST_N];
static u32 g_hist_n, g_hist_t;
volatile u32 g7_bat_delay = 0xFu;   /* ADC start delay for the PMU mux (SDK value) */
volatile u32 g7_power_boot_wkup;    /* P3_WKUP_PND at boot */
volatile u32 g7_power_off_req;      /* CDC `pwr off` */
volatile u32 g7_power_idle_min = G7_PWR_IDLE_OFF_MIN_DEFAULT;
static u8 g_wake_home;              /* this boot: woken by Home alone */
static u8 g_stage;                  /* 0 on, 1 disconnecting, 2 settling */
static u8 g_reason;
static u32 g_t0, g_down_t0, g_resend_t;

int g7_ext_power(void)
{
    return (PORTC_REG(PORT_IN) & PC3) ? 1 : 0;
}

int g7_power_off_pending(void)
{
    return g_stage != 0u;
}

int g7_power_led_early(void)
{
    return g_wake_home;
}

uint32_t g7_power_wake_eff(void)
{
    return g7_power_wake_by(&g_pw) == G7_PWR_WAKE_BY_HOME ? G7_WK_HOME : g7_power_boot_wkup;
}

void g7_power_boot(void)
{
    /* PC03 as stock app_core 0x1e48bee: input, no pulls, digital. */
    PORTC_REG(PORT_PU) &= ~PC3;
    PORTC_REG(PORT_PD) &= ~PC3;
    PORTC_REG(PORT_DIR) |= PC3;
    PORTC_REG(PORT_DIE) |= PC3;
    g7_power_init(&g_pw);
    g7_power_boot_wkup = g7_wkup_pending();
    g_ready = 1;
    g7_log("power: boot wkup_pnd=0x%02x ext5v=%u (wake: Home, 5 V; `pwr` for status)",
           (unsigned)g7_power_boot_wkup, (unsigned)g7_ext_power());
    g7_log("power: wkup regs src|sub|en|edge=%08x", (unsigned)g7_wkup_regs());
    /* A Home bit (0xff = not a wake): on only after the power-on hold,
     * counted from boot.  With the 5 V bit as well it may be a plug-in
     * (both read 0x06, HYPOTHESES #40): g7_power_wake_step decides. */
    u32 wk = g7_power_boot_wkup;
    if (wk != G7_WK_INVALID && (wk & G7_WK_HOME)) {
        g_wake_home = 1u;
        g7_power_wake_begin(&g_pw, 0u, (wk & G7_WK_5V) != 0u);
        g7_led_power(G7_LED_PWR_WAKE);
        g7_log("power: Home wake: on after %u ms held (ring amber)%s",
               (unsigned)G7_PWR_ON_HOLD_MS,
               (wk & G7_WK_5V) ? "; Home not down = a plug-in, on" : "");
    }
}

static void bat_tick(u32 now)
{
    if (g_bat_phase == 0u) {
        if ((u32)(now - g_bat_t) < BAT_PERIOD_MS && g_bat_n != 0u) {
            return;
        }
        g_bat_t = now;
        int v = g7_pmu_adc(0u, BAT_READS, g7_bat_delay);
        g7_vbg_raw = v < 0 ? 0u : (u32)v;
        g_bat_phase = 1u;
        return;
    }
    if (g_bat_phase == 2u) {
        g_bat_phase = 0u;
        int l = g7_pmu_adc(6u, BAT_READS, g7_bat_delay);   /* 1/4 LDO5V */
        g7_ldo5v_raw = l < 0 ? 0u : (u32)l;
        if (g_hist_n == 0u || (u32)(now - g_hist_t) >= HIST_EVERY_MS) {
            g_hist_t = now;
            u32 i = g_hist_n % HIST_N;
            g_hist[i].t_s = (uint16_t)(now / 1000u);
            g_hist[i].vbg = (uint16_t)g7_vbg_raw;
            g_hist[i].vbat = (uint16_t)g7_vbat_raw;
            g_hist[i].ldo = (uint16_t)g7_ldo5v_raw;
            g_hist[i].mv = (uint16_t)g7_vbat_mv_last;
            g_hist[i].ext = (uint8_t)g7_ext_power();
            g_hist_n++;
        }
        return;
    }
    g_bat_phase = 2u;
    int v = g7_pmu_adc(5u, BAT_READS, g7_bat_delay);
    g7_vbat_raw = v < 0 ? 0u : (u32)v;
    g_bat_n++;
    u32 mv = (v < 0) ? 0u : g7_vbat_from_raw((u32)v, g7_vbg_raw);
    g7_vbat_mv_last = mv;
    if (mv != 0u) {
        u8 was_low = g_pw.low;
        g7_power_bat_sample(&g_pw, now, mv, g7_ext_power());
        if (g_pw.low != was_low) {
            g7_log("power: battery %s (%u mV, %d%%)", g_pw.low ? "low" : "ok",
                   (unsigned)g_pw.mv, g7_bat_percent(g_pw.mv));
        }
    }
}

static int sticks_or_triggers_active(void)
{
    for (int a = 0; a < 4; a++) {
        int v = g7_stick_out(a);
        if (v > STICK_ACTIVE || v < -STICK_ACTIVE) {
            return 1;
        }
    }
    return g7_trig_hid(0) > TRIG_ACTIVE || g7_trig_hid(1) > TRIG_ACTIVE;
}

static void __attribute__((noinline)) power_off_final(void)
{
    g7_log("power: off now (%s); wake with Home or by plugging in 5 V",
           g7_power_reason_name(g_reason));
    os_time_dly(5);                     /* let the log task send the line */
    g7_guard_clear_run();               /* deliberate: not an unstable boot */
    g7_led_off_now();
    g7_rumble_power_off();
    (void)g7_imu_sleep();
    g7_stick_power_off();
    g7_board_pled_set(0);
    g7_softoff_now();                   /* does not return */
}

__attribute__((noinline)) void g7_power_tick(u32 now, u32 logical, int moved)
{
    if (!g_ready) {
        return;
    }
    bat_tick(now);

    if (g_stage == 0u && g7_power_waking(&g_pw)) {
        /* Woken by Home: amber until held G7_PWR_ON_HOLD_MS; let go earlier
         * and it goes back off (BT has not started: nothing to disconnect). */
        int w = g7_power_wake_step(&g_pw, now, (logical & G7_ID_BIT(G7_ID_HOME)) != 0u);
        if (w == G7_PWR_WAKE_HOLD) {
            g7_led_power(G7_LED_PWR_WAKE);
            return;
        }
        if (w == G7_PWR_WAKE_OFF) {
            g_reason = G7_PWR_OFF_TAP;
            g_stage = 2u;
            g7_led_power(G7_LED_PWR_DARK);
            power_off_final();
        }
        if (g7_power_wake_by(&g_pw) == G7_PWR_WAKE_BY_HOME) {
            g7_log("power: on (Home held %u ms)", (unsigned)now);
        } else {
            g7_log("power: on (plug-in: Home not down by %u ms)", (unsigned)now);
        }
        g7_led_power(G7_LED_PWR_NORMAL);
    }
    if (g_stage == 0u) {
        g7_power_in_t in;
        const u32 home = G7_ID_BIT(G7_ID_HOME);
        g_pw.idle_off_ms = g7_power_idle_min * 60000u;
        in.connected = g7_bt_connected() ? 1u : 0u;
        in.keep_on = (g7_ext_power() || g7_usb_port_open() || g7_trig_calibrating()) ? 1u : 0u;
        in.activity = (logical != 0u || moved || sticks_or_triggers_active()) ? 1u : 0u;
        /* The extra buttons (IDs 17/18/31/32, the back buttons) are pressed by
         * the grip while Home is held (live 2026-12-25: ID31 held through
         * every Home hold of a test, so it never armed): they don't cancel
         * the Home-held off. notes/16. */
        const u32 grip = G7_ID_BIT(G7_ID_17) | G7_ID_BIT(G7_ID_18) |
                         G7_ID_BIT(G7_ID_31) | G7_ID_BIT(G7_ID_32);
        const u32 l = logical & ~grip;
        in.home_down = (l & home) ? 1u : 0u;
        in.home_only = (l == home) ? 1u : 0u;
        {   /* radio held by the mode (middle, or charging only): off unplugged */
            extern volatile u32 g7_mode;
            in.wired = (g7_mode == G7_MODE_WIRED || g7_mode == G7_MODE_CHARGE) ? 1u : 0u;
        }
        in.ext = g7_ext_power() ? 1u : 0u;
        int r = g7_power_step(&g_pw, now, &in);
        if (g7_power_off_req) {
            g7_power_off_req = 0;
            r = G7_PWR_OFF_CMD;
        }
        g7_led_power(g7_power_armed(&g_pw) ? G7_LED_PWR_DARK
                     : g_pw.low ? G7_LED_PWR_LOW : G7_LED_PWR_NORMAL);
        if (r == G7_PWR_OFF_NONE) {
            return;
        }
        g_reason = (u8)r;
        g_stage = 1u;
        g_t0 = g_resend_t = now;
        g7_led_power(G7_LED_PWR_DARK);
        g7_log("power: off (%s): bt link=%u, battery %u mV", g7_power_reason_name(r),
               (unsigned)g7_bt_link_up(), (unsigned)g_pw.mv);
        g7_bt_halt();
        return;
    }
    if (g_stage == 1u) {
        int link = g7_bt_link_up();
        if (link && (u32)(now - g_t0) < OFF_DISCONNECT_MS) {
            if ((u32)(now - g_resend_t) >= OFF_RESEND_MS) {
                g_resend_t = now;
                g7_bt_halt();           /* re-sends the disconnect */
            }
            return;
        }
        g7_log("power: link %s after %u ms", link ? "still up" : "down",
               (unsigned)(now - g_t0));
        g7_bt_halt();                   /* link down: scan off */
        g_stage = 2u;
        g_down_t0 = now;
        return;
    }
    if ((u32)(now - g_down_t0) >= OFF_SETTLE_MS) {
        power_off_final();
    }
}

static const char *skipw(const char *p, int n)
{
    p += n;
    while (*p == ' ') {
        p++;
    }
    return p;
}

static int starts(const char *a, const char *w)
{
    while (*w) {
        if (*a++ != *w++) {
            return 0;
        }
    }
    return *a == '\0' || *a == ' ';
}

static int parse_dec(const char *p, u32 *v)
{
    int any = 0;
    *v = 0;
    while (*p >= '0' && *p <= '9') {
        *v = *v * 10u + (u32)(*p++ - '0');
        any = 1;
    }
    return any;
}

__attribute__((noinline)) void g7_power_console(const char *a)
{
    u32 v;
    while (*a == ' ') a++;
    if (*a == '\0') {
        g7_log("pwr: bat=%u mV %d%% last=%u vbg=%u vbat=%u ldo5v=%u dly=%u n=%u bad=%u",
               (unsigned)g_pw.mv, g7_bat_percent(g_pw.mv), (unsigned)g7_vbat_mv_last,
               (unsigned)g7_vbg_raw, (unsigned)g7_vbat_raw, (unsigned)g7_ldo5v_raw,
               (unsigned)g7_bat_delay, (unsigned)g_bat_n, (unsigned)g_pw.bad_samples);
        g7_log("pwr: low=%u crit=%u ext5v=%u usb=%u bt=%u armed=%u stage=%u wk@boot=%02x",
               (unsigned)g_pw.low, (unsigned)g_pw.crit_timing, (unsigned)g7_ext_power(),
               (unsigned)g7_usb_port_open(), (unsigned)g7_bt_connected(),
               (unsigned)g7_power_armed(&g_pw), (unsigned)g_stage,
               (unsigned)g7_power_boot_wkup);
        g7_log("pwr: idle %u s; off after %u min connected (0 never), %u min no host",
               (unsigned)(((u32)jiffies_msec() - g_pw.idle_t0) / 1000u),
               (unsigned)g7_power_idle_min, (unsigned)(G7_PWR_NOHOST_OFF_MS / 60000u));
        return;
    }
    if (starts(a, "hist")) {
        u32 n = g_hist_n < HIST_N ? g_hist_n : HIST_N;
        g7_log("pwr: hist %u of %u (every %u s): t vbg vbat ldo5v mV ext",
               (unsigned)n, (unsigned)g_hist_n, (unsigned)(HIST_EVERY_MS / 1000u));
        for (u32 k = 0; k < n; k++) {
            u32 i = (g_hist_n - n + k) % HIST_N;
            g7_log("pwr h %u %u %u %u %u %u", (unsigned)g_hist[i].t_s, (unsigned)g_hist[i].vbg,
                   (unsigned)g_hist[i].vbat, (unsigned)g_hist[i].ldo, (unsigned)g_hist[i].mv,
                   (unsigned)g_hist[i].ext);
        }
        return;
    }
    if (starts(a, "off")) {
        g7_power_off_req = 1;
        g7_log("pwr: powering off (wake with Home or by plugging in 5 V)");
        return;
    }
    if (starts(a, "idle")) {
        if (!parse_dec(skipw(a, 4), &v) || v > 240u) goto usage;
        g7_power_idle_min = v;
        g7_log("pwr: idle off %u min (0 = never; RAM only)", (unsigned)v);
        return;
    }
    if (starts(a, "dly")) {
        if (!parse_dec(skipw(a, 3), &v) || v > 15u) goto usage;
        g7_bat_delay = v;
        g7_log("pwr: ADC start delay %u", (unsigned)v);
        return;
    }
    if (starts(a, "sw")) {   /* unattended mode tests (notes/24) */
        extern void g7_mode_sim_switch(int pos);
        const char *w = skipw(a, 2);
        int pos = starts(w, "dongle") ? 0 : starts(w, "mid") ? 1 : starts(w, "bt") ? 2
                : starts(w, "auto") ? -1 : -2;
        if (pos == -2) goto usage;
        g7_mode_sim_switch(pos);
        return;
    }
    if (starts(a, "home")) {
        extern void g7_mode_sim_home(void);
        g7_mode_sim_home();
        g7_log("pwr: Home press (mode logic only)");
        return;
    }
usage:
    g7_log("pwr: usage: pwr [hist|off|idle <min 0-240>|dly <0-15>|sw dongle|mid|bt|auto|home]");
}
