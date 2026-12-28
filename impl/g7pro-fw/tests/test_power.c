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

    printf("test_power: %d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
