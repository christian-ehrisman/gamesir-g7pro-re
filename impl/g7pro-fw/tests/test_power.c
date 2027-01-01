#include <stdio.h>
#include "g7_power.h"

static int checks, failed;
#define CHECK(c) do { checks++; if (!(c)) { failed++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

/* Run the policy every 10 ms from t0 for ms; returns the first off reason
 * and its time in *at (or NONE). */
static int run(g7_power_t *p, uint32_t *t, uint32_t ms, const g7_power_in_t *in, uint32_t *at)
{
    uint32_t end = *t + ms;
    for (; *t < end; *t += 10u) {
        int r = g7_power_step(p, *t, in);
        if (r != G7_PWR_OFF_NONE) {
            if (at) *at = *t;
            return r;
        }
    }
    return G7_PWR_OFF_NONE;
}

int main(void)
{
    g7_power_t p;
    g7_power_in_t in = {0};
    uint32_t t = 1000u, at = 0;

    /* Connected and idle: off after the default 10 min, not before. */
    g7_power_init(&p);
    in.connected = 1;
    CHECK(p.idle_off_ms == 600000u);
    CHECK(run(&p, &t, 599990u, &in, &at) == G7_PWR_OFF_NONE);
    CHECK(run(&p, &t, 100u, &in, &at) == G7_PWR_OFF_IDLE);

    /* Activity restarts the count. */
    g7_power_init(&p);
    t = 1000u;
    CHECK(run(&p, &t, 500000u, &in, &at) == G7_PWR_OFF_NONE);
    in.activity = 1;
    CHECK(run(&p, &t, 10u, &in, &at) == G7_PWR_OFF_NONE);
    in.activity = 0;
    CHECK(run(&p, &t, 500000u, &in, &at) == G7_PWR_OFF_NONE);
    CHECK(run(&p, &t, 200000u, &in, &at) == G7_PWR_OFF_IDLE);

    /* idle_off_ms 0 = never. */
    g7_power_init(&p);
    p.idle_off_ms = 0;
    t = 1000u;
    CHECK(run(&p, &t, 3600000u, &in, &at) == G7_PWR_OFF_NONE);

    /* Not connected: off after the reconnect window. */
    g7_power_init(&p);
    in.connected = 0;
    t = 1000u;
    CHECK(run(&p, &t, G7_PWR_NOHOST_OFF_MS - 10u, &in, &at) == G7_PWR_OFF_NONE);
    CHECK(run(&p, &t, 100u, &in, &at) == G7_PWR_OFF_NOHOST);

    /* A link change starts a new count: 4 min down, connect, 9 min idle. */
    g7_power_init(&p);
    t = 1000u;
    CHECK(run(&p, &t, 240000u, &in, &at) == G7_PWR_OFF_NONE);
    in.connected = 1;
    CHECK(run(&p, &t, 540000u, &in, &at) == G7_PWR_OFF_NONE);
    in.connected = 0;
    CHECK(run(&p, &t, 240000u, &in, &at) == G7_PWR_OFF_NONE);

    /* keep_on (5 V / console): never an automatic off. */
    g7_power_init(&p);
    in.connected = 0;
    in.keep_on = 1;
    t = 1000u;
    CHECK(run(&p, &t, 3600000u, &in, &at) == G7_PWR_OFF_NONE);
    in.keep_on = 0;
    CHECK(run(&p, &t, G7_PWR_NOHOST_OFF_MS - 10u, &in, &at) == G7_PWR_OFF_NONE);

    /* Home alone held 5 s: armed (dark), off 300 ms after release. */
    g7_power_init(&p);
    in.connected = 1;
    in.keep_on = 1;                 /* works on 5 V too */
    t = 1000u;
    in.home_only = in.home_down = in.activity = 0;
    CHECK(run(&p, &t, 100u, &in, &at) == G7_PWR_OFF_NONE);       /* Home up since boot */
    in.home_only = in.home_down = in.activity = 1;
    CHECK(run(&p, &t, G7_PWR_HOME_OFF_MS - 10u, &in, &at) == G7_PWR_OFF_NONE);
    CHECK(!g7_power_armed(&p));
    CHECK(run(&p, &t, 20u, &in, &at) == G7_PWR_OFF_NONE);
    CHECK(g7_power_armed(&p));
    CHECK(run(&p, &t, 60000u, &in, &at) == G7_PWR_OFF_NONE);   /* still held: stays on */
    in.home_only = in.home_down = in.activity = 0;
    uint32_t rel = t;
    CHECK(run(&p, &t, 1000u, &in, &at) == G7_PWR_OFF_HOME);
    CHECK(at - rel >= G7_PWR_RELEASE_MS && at - rel < G7_PWR_RELEASE_MS + 20u);

    /* The press that woke the pad, held on (people hold Home to turn a pad
     * on): not an off request, however long; the next hold after a release
     * is. */
    g7_power_init(&p);
    in.connected = 1;
    in.keep_on = 0;
    t = 1000u;
    in.home_only = in.home_down = in.activity = 1;
    CHECK(run(&p, &t, 8000u, &in, &at) == G7_PWR_OFF_NONE && !g7_power_armed(&p));
    in.home_only = in.home_down = in.activity = 0;
    CHECK(run(&p, &t, 2000u, &in, &at) == G7_PWR_OFF_NONE && !g7_power_armed(&p));
    in.home_only = in.home_down = in.activity = 1;
    CHECK(run(&p, &t, G7_PWR_HOME_OFF_MS + 20u, &in, &at) == G7_PWR_OFF_NONE && g7_power_armed(&p));
    in.home_only = in.home_down = in.activity = 0;
    CHECK(run(&p, &t, 1000u, &in, &at) == G7_PWR_OFF_HOME);
    in.keep_on = 1;

    /* Home in a combo (not alone) never arms; a short press never arms. */
    g7_power_init(&p);
    t = 1000u;
    in.home_only = 0;
    in.home_down = 1;
    CHECK(run(&p, &t, 10000u, &in, &at) == G7_PWR_OFF_NONE && !g7_power_armed(&p));
    in.home_only = 1;
    CHECK(run(&p, &t, 3000u, &in, &at) == G7_PWR_OFF_NONE);
    in.home_only = 0;               /* another button joins: timing restarts */
    CHECK(run(&p, &t, 10u, &in, &at) == G7_PWR_OFF_NONE);
    in.home_only = 1;
    CHECK(run(&p, &t, 3000u, &in, &at) == G7_PWR_OFF_NONE && !g7_power_armed(&p));
    in.home_only = in.home_down = 0;

    /* Battery: filter, percent, low flag with hysteresis. */
    g7_power_init(&p);
    in = (g7_power_in_t){0};
    in.connected = 1;
    t = 1000u;
    g7_power_bat_sample(&p, t, 4000u, 0);
    CHECK(p.mv == 4000u && !p.low);
    g7_power_bat_sample(&p, t, 100u, 0);          /* insane: dropped */
    CHECK(p.mv == 4000u && p.bad_samples == 1u);
    for (int i = 0; i < 60; i++) g7_power_bat_sample(&p, t, 3600u, 0);
    CHECK(p.mv >= 3599u && p.mv <= 3601u && p.low);
    for (int i = 0; i < 60; i++) g7_power_bat_sample(&p, t, 3720u, 0);
    CHECK(p.low);                                 /* inside the hysteresis */
    for (int i = 0; i < 60; i++) g7_power_bat_sample(&p, t, 3800u, 0);
    CHECK(!p.low);

    /* Critical for 30 s: off; a recovery in between restarts it. */
    for (int i = 0; i < 60; i++) { g7_power_bat_sample(&p, t, 3300u, 0); }
    CHECK(p.crit_timing);
    uint32_t c0 = t;
    in.activity = 1;                              /* in use: still goes off */
    CHECK(run(&p, &t, G7_BAT_CRIT_MS - 10u, &in, &at) == G7_PWR_OFF_NONE);
    CHECK(run(&p, &t, 100u, &in, &at) == G7_PWR_OFF_LOWBAT);
    CHECK(at - c0 >= G7_BAT_CRIT_MS);
    for (int i = 0; i < 60; i++) g7_power_bat_sample(&p, t, 3500u, 0);
    CHECK(!p.crit_timing);
    /* Charging (5 V): never low or critical; the rail reads ~5.5 V there. */
    for (int i = 0; i < 60; i++) g7_power_bat_sample(&p, t, 3300u, 1);
    CHECK(!p.low && !p.crit_timing);
    g7_power_bat_sample(&p, t, 5570u, 1);
    CHECK(p.last_mv == 5570u);
    g7_power_bat_sample(&p, t, 6600u, 1);              /* beyond even the USB rail */
    CHECK(p.last_mv == 5570u);
    /* Unplugged: the filter reseeds from the first battery sample. */
    for (int i = 0; i < 10; i++) g7_power_bat_sample(&p, t, 5570u, 1);
    g7_power_bat_sample(&p, t, 3900u, 0);
    CHECK(p.mv == 3900u);
    g7_power_bat_sample(&p, t, 5570u, 0);              /* on battery: insane, dropped */
    CHECK(p.mv == 3900u);

    CHECK(g7_bat_percent(0) == -1);
    CHECK(g7_bat_percent(3000) == 0);
    CHECK(g7_bat_percent(3400) == 0);
    CHECK(g7_bat_percent(3680) == 10);
    CHECK(g7_bat_percent(3820) == 50);
    CHECK(g7_bat_percent(3845) == 55);
    CHECK(g7_bat_percent(4180) == 100);
    CHECK(g7_bat_percent(4300) == 100);
    {
        int prev = -1, mono = 1;
        for (uint32_t mv = 3300; mv <= 4300; mv += 5) {
            int pc = g7_bat_percent(mv);
            if (pc < prev) mono = 0;
            prev = pc;
        }
        CHECK(mono);
    }

    /* Middle switch position (stock "wired"): on only with 5 V. */
    {
        g7_power_in_t w = {0};
        g7_power_init(&p);
        t = 1000u;
        w.wired = 1;
        w.ext = 1;
        w.keep_on = 1;
        CHECK(run(&p, &t, 3600000u, &w, &at) == G7_PWR_OFF_NONE);   /* plugged: stays on */
        w.ext = 0;                                                 /* unplugged */
        CHECK(run(&p, &t, G7_PWR_WIRED_GRACE_MS - 10u, &w, &at) == G7_PWR_OFF_NONE);
        CHECK(run(&p, &t, 20u, &w, &at) == G7_PWR_OFF_WIRED);
        /* A wiggle shorter than the grace is not off. */
        g7_power_init(&p);
        w.ext = 0;
        CHECK(run(&p, &t, 500u, &w, &at) == G7_PWR_OFF_NONE);
        w.ext = 1;
        CHECK(run(&p, &t, 10u, &w, &at) == G7_PWR_OFF_NONE);
        w.ext = 0;
        CHECK(run(&p, &t, G7_PWR_WIRED_GRACE_MS - 10u, &w, &at) == G7_PWR_OFF_NONE);
        /* The console open flag (keep_on) does not hold it up unplugged. */
        CHECK(run(&p, &t, 20u, &w, &at) == G7_PWR_OFF_WIRED);
        /* Not while Home is down (it would wake straight back up); after its
         * release, the grace again. */
        g7_power_init(&p);
        w.keep_on = 0;
        w.home_down = 1;
        CHECK(run(&p, &t, 4000u, &w, &at) == G7_PWR_OFF_NONE);
        w.home_down = 0;
        uint32_t t0 = t;
        CHECK(run(&p, &t, 5000u, &w, &at) == G7_PWR_OFF_WIRED);
        CHECK(at - t0 >= G7_PWR_WIRED_GRACE_MS && at - t0 <= G7_PWR_WIRED_GRACE_MS + 10u);
        /* Other positions: no effect. */
        g7_power_init(&p);
        w.wired = 0;
        w.connected = 1;
        CHECK(run(&p, &t, 60000u, &w, &at) == G7_PWR_OFF_NONE);
        CHECK(g7_power_reason_name(G7_PWR_OFF_WIRED)[0] == 's');
    }

    /* Power-on by Home: hold G7_PWR_ON_HOLD_MS from boot, else back off. */
    {
        g7_power_t p;
        uint32_t now;
        int r = 0;
        /* Not a Home wake: on at once. */
        g7_power_init(&p);
        CHECK(!g7_power_waking(&p));
        CHECK(g7_power_wake_step(&p, 0u, 0) == G7_PWR_WAKE_ON);
        /* Held through: HOLD until 2 s (debounce shows it at 40 ms), then ON. */
        g7_power_init(&p);
        g7_power_wake_begin(&p, 0u, 0);
        CHECK(g7_power_waking(&p));
        for (now = 180u; now < 220u; now += 10u) {
            CHECK(g7_power_wake_step(&p, now, 0) == G7_PWR_WAKE_HOLD);
        }
        for (now = 220u; now < G7_PWR_ON_HOLD_MS; now += 10u) {
            r = g7_power_wake_step(&p, now, 1);
            if (r != G7_PWR_WAKE_HOLD) {
                break;
            }
        }
        CHECK(r == G7_PWR_WAKE_HOLD && now == G7_PWR_ON_HOLD_MS);
        CHECK(g7_power_wake_step(&p, now, 1) == G7_PWR_WAKE_ON);
        CHECK(!g7_power_waking(&p));
        /* ON stays ON: letting go afterwards is not an off. */
        CHECK(g7_power_wake_step(&p, now + 10u, 0) == G7_PWR_WAKE_ON);
        /* Let go at 1.9 s: OFF. */
        g7_power_init(&p);
        g7_power_wake_begin(&p, 0u, 0);
        CHECK(g7_power_wake_step(&p, 200u, 1) == G7_PWR_WAKE_HOLD);
        CHECK(g7_power_wake_step(&p, 1900u, 1) == G7_PWR_WAKE_HOLD);
        CHECK(g7_power_wake_step(&p, 1910u, 0) == G7_PWR_WAKE_OFF);
        CHECK(g7_power_waking(&p));
        /* A tap that ended during boot (never seen down): OFF at 500 ms. */
        g7_power_init(&p);
        g7_power_wake_begin(&p, 0u, 0);
        CHECK(g7_power_wake_step(&p, 180u, 0) == G7_PWR_WAKE_HOLD);
        CHECK(g7_power_wake_step(&p, G7_PWR_ON_SEEN_MS - 10u, 0) == G7_PWR_WAKE_HOLD);
        CHECK(g7_power_wake_step(&p, G7_PWR_ON_SEEN_MS, 0) == G7_PWR_WAKE_OFF);
        /* Wraparound-safe: t0 near the top of the counter. */
        g7_power_init(&p);
        g7_power_wake_begin(&p, 0xFFFFFF00u, 0);
        CHECK(g7_power_wake_step(&p, 0x00000100u, 1) == G7_PWR_WAKE_HOLD);
        CHECK(g7_power_wake_step(&p, 0xFFFFFF00u + G7_PWR_ON_HOLD_MS, 1) == G7_PWR_WAKE_ON);
        CHECK(g7_power_reason_name(G7_PWR_OFF_TAP)[0] == 'H');
        CHECK(g7_power_wake_by(&p) == G7_PWR_WAKE_BY_HOME);
        /* 5 V bit too (0x06): never seen down = a plug-in, on at 500 ms. */
        g7_power_init(&p);
        g7_power_wake_begin(&p, 0u, 1);
        CHECK(g7_power_wake_step(&p, 180u, 0) == G7_PWR_WAKE_HOLD);
        CHECK(g7_power_wake_step(&p, G7_PWR_ON_SEEN_MS, 0) == G7_PWR_WAKE_ON);
        CHECK(g7_power_wake_by(&p) == G7_PWR_WAKE_BY_PLUG);
        CHECK(!g7_power_waking(&p));
        /* ... but a press seen down still has to be held. */
        g7_power_init(&p);
        g7_power_wake_begin(&p, 0u, 1);
        CHECK(g7_power_wake_step(&p, 200u, 1) == G7_PWR_WAKE_HOLD);
        CHECK(g7_power_wake_step(&p, 1200u, 0) == G7_PWR_WAKE_OFF);
        CHECK(g7_power_wake_by(&p) == G7_PWR_WAKE_BY_TAP);
        g7_power_init(&p);
        g7_power_wake_begin(&p, 0u, 1);
        CHECK(g7_power_wake_step(&p, 200u, 1) == G7_PWR_WAKE_HOLD);
        CHECK(g7_power_wake_step(&p, G7_PWR_ON_HOLD_MS, 1) == G7_PWR_WAKE_ON);
        CHECK(g7_power_wake_by(&p) == G7_PWR_WAKE_BY_HOME);
        /* Battery tap never seen: TAP. */
        g7_power_init(&p);
        g7_power_wake_begin(&p, 0u, 0);
        CHECK(g7_power_wake_step(&p, G7_PWR_ON_SEEN_MS, 0) == G7_PWR_WAKE_OFF);
        CHECK(g7_power_wake_by(&p) == G7_PWR_WAKE_BY_TAP);
    }

    printf("test_power: %d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
