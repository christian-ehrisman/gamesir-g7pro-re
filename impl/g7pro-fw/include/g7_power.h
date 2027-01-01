#ifndef G7_POWER_H
#define G7_POWER_H

#include <stdint.h>

/* Power policy and battery state (hardware-independent, host-tested).
 *
 * When to turn off, as stock (notes/22; GameSir C2 open firmware gp_power.h
 * for the same chip family):
 *  - connected, nothing pressed or moved for idle_off_ms (stock: a
 *    per-profile setting in minutes, 0 = never, 0x1e12c8e; default here 10);
 *  - not connected for G7_PWR_NOHOST_OFF_MS (the reconnect window, notes/21);
 *  - Home alone held G7_PWR_HOME_OFF_MS: LEDs go dark, off once Home is let
 *    go (going off with Home down wakes the pad straight back up); "alone"
 *    ignores the back buttons, which the grip presses (target glue).  Only
 *    once Home has been up since boot: the press that woke the pad, held on,
 *    is not an off request (people hold Home to turn a pad on);
 *  - battery below G7_BAT_CRIT_MV for G7_BAT_CRIT_MS;
 *  - mode switch in the middle (stock "wired") without 5 V for
 *    G7_PWR_WIRED_GRACE_MS, once Home is up: the middle means off unless
 *    plugged in, as stock (a Home press there wakes, boots and goes off).
 * With external 5 V (USB or the dock) or the CDC console open there is no
 * automatic off (the host powers the pad); Home-held still works.
 *
 * Turning on with Home (user rule 2026-12-29): a wake with the Home bit turns
 * the pad on only once Home has been held G7_PWR_ON_HOLD_MS, counted from
 * boot (the chip is running ~0.2 s after the press); the ring is amber while
 * it waits.  Let go earlier and the pad goes straight back off.  Home never
 * seen down by G7_PWR_ON_SEEN_MS: on battery a tap that ended during boot
 * (off); with the 5 V bit also set a plug-in (on), since plugging in sets
 * the Home bit too and a Home wake on USB sets the 5 V bit (both read 0x06,
 * HYPOTHESES #40).  A cold boot and every reset turn on at once.
 * Every value here is in notes/16. */

#define G7_PWR_IDLE_OFF_MIN_DEFAULT 10u
#define G7_PWR_NOHOST_OFF_MS   300000u  /* = G7_REPAGE_WINDOW_MS (g7_bt.c) */
#define G7_PWR_HOME_OFF_MS     5000u
#define G7_PWR_RELEASE_MS      300u     /* Home's release bounce settles */
#define G7_PWR_WIRED_GRACE_MS  1000u    /* middle, unplugged: a cable wiggle is not off */
#define G7_PWR_ON_HOLD_MS      2000u    /* Home wake: hold this long to turn on */
#define G7_PWR_ON_SEEN_MS      500u     /* the waking press shows up (debounced) by then */

/* Battery (1-cell Li-ion 1200 mAh, VBAT via the PMU ADC mux). */
#define G7_BAT_LOW_MV          3680u    /* ~10 %: amber status ring */
#define G7_BAT_LOW_CLEAR_MV    3750u    /* hysteresis */
#define G7_BAT_CRIT_MV         3400u    /* off after G7_BAT_CRIT_MS below */
#define G7_BAT_CRIT_MS         30000u
#define G7_BAT_MIN_SANE_MV     2500u    /* samples outside are dropped */
#define G7_BAT_MAX_SANE_MV     4600u    /* on battery; with 5 V the pin reads the USB rail */
#define G7_BAT_MAX_EXT_MV      6500u
#define G7_BAT_EMA_SHIFT       3u       /* filter: 1/8 of each 2 s sample */

enum {
    G7_PWR_OFF_NONE = 0,
    G7_PWR_OFF_IDLE,        /* connected, idle */
    G7_PWR_OFF_NOHOST,      /* no host for the reconnect window */
    G7_PWR_OFF_HOME,        /* Home held */
    G7_PWR_OFF_LOWBAT,      /* battery critical */
    G7_PWR_OFF_CMD,         /* CDC `pwr off` */
    G7_PWR_OFF_WIRED,       /* switch in the middle, no 5 V */
    G7_PWR_OFF_TAP,         /* woken by Home, let go before G7_PWR_ON_HOLD_MS */
};

/* g7_power_wake_step() */
enum { G7_PWR_WAKE_ON = 0, G7_PWR_WAKE_HOLD, G7_PWR_WAKE_OFF };

typedef struct {
    uint8_t connected;      /* host link up */
    uint8_t keep_on;        /* 5 V present or console open: no automatic off */
    uint8_t activity;       /* a button down, a stick/trigger off rest, mouse output */
    uint8_t home_only;      /* Home is the only button down */
    uint8_t home_down;      /* Home down (alone or not) */
    uint8_t wired;          /* mode switch in the middle (stock "wired") */
    uint8_t ext;            /* 5 V present (USB or dock) */
} g7_power_in_t;

typedef struct {
    uint32_t idle_off_ms;   /* 0 = never */
    uint32_t idle_t0;
    uint8_t started, was_connected;
    uint8_t home_timing, armed, released;
    uint8_t home_seen_up;   /* Home was up at least once since boot */
    uint8_t waking;         /* Home wake: waiting for the power-on hold */
    uint8_t wake_seen;      /* the waking press was seen down */
    uint8_t wake_plug;      /* the 5 V bit was set too: maybe a plug-in */
    uint8_t wake_by;        /* G7_PWR_WAKE_BY_* once decided */
    uint32_t wake_t0;
    uint32_t home_t0, rel_t0;
    uint8_t wired_timing;
    uint32_t wired_t0;
    /* battery */
    uint32_t mv_q;          /* filtered mV << G7_BAT_EMA_SHIFT */
    uint16_t mv;            /* filtered mV (0: no sample yet) */
    uint16_t last_mv;       /* last raw sample */
    uint32_t bad_samples;
    uint8_t low, crit_timing, ext;
    uint32_t crit_t0;
} g7_power_t;

void g7_power_init(g7_power_t *p);
/* Returns G7_PWR_OFF_* once it is time to turn off (then keeps returning it). */
int g7_power_step(g7_power_t *p, uint32_t now_ms, const g7_power_in_t *in);
/* Home held long enough: LEDs dark, off on release. */
int g7_power_armed(const g7_power_t *p);
/* This boot's wake had the Home bit: the hold that turns the pad on starts
 * counting at t0_ms (boot).  plug: the 5 V bit was set as well. */
void g7_power_wake_begin(g7_power_t *p, uint32_t t0_ms, int plug);
/* How the gate ended: 0 still waiting / no gate, HOME held, PLUG (never seen
 * down with the 5 V bit), TAP (going off). */
enum { G7_PWR_WAKE_BY_NONE = 0, G7_PWR_WAKE_BY_HOME, G7_PWR_WAKE_BY_PLUG,
       G7_PWR_WAKE_BY_TAP };
int g7_power_wake_by(const g7_power_t *p);
/* Each tick while waking: G7_PWR_WAKE_HOLD (ring amber, nothing else runs),
 * then G7_PWR_WAKE_ON once (and from then on), or G7_PWR_WAKE_OFF (go
 * back off). */
int g7_power_wake_step(g7_power_t *p, uint32_t now_ms, int home_down);
int g7_power_waking(const g7_power_t *p);
/* One battery sample in mV (every 2 s). ext: 5 V present: the pin then reads
 * the USB-fed rail (~5.5 V measured on USB, notes/22), so low/critical are
 * not judged; the filter restarts whenever ext changes. */
void g7_power_bat_sample(g7_power_t *p, uint32_t now_ms, uint32_t mv, int ext);
/* Open-circuit Li-ion estimate, 0..100; -1 for mv == 0. */
int g7_bat_percent(uint32_t mv);
const char *g7_power_reason_name(int reason);

#endif
