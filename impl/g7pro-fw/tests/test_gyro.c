#include <stdio.h>
#include <string.h>
#include "g7_gyro.h"

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)
#define NEAR(a, b, tol) (((a) - (b)) <= (tol) && ((b) - (a)) <= (tol))

/* user-frame helpers: yaw right deg/s, pitch up deg/s, roll right deg/s ->
 * raw gyro; up vector (Q12-ish floats as ints of 8192 = 1 g) -> raw accel */
static void mk(int16_t raw[6], double yaw_r, double pitch_u, double roll_r,
               double ux, double uy, double uz)
{
    raw[0] = (int16_t)(-yaw_r * 1000.0 / 70.0);
    raw[1] = (int16_t)(pitch_u * 1000.0 / 70.0);
    raw[2] = (int16_t)(-roll_r * 1000.0 / 70.0);
    raw[3] = (int16_t)(ux * 8192);
    raw[4] = (int16_t)(uy * 8192);
    raw[5] = (int16_t)(-uz * 8192);
}

static g7_gyro_cfg_t mouse_cfg(void)
{
    g7_gyro_cfg_t c = { G7_GYRO_MOUSE, G7_GACT_ALWAYS, 0xFF, G7_GSPACE_LOCAL_YAW,
                        25, 0, 0, 100, 0, 0, 0 };
    return c;
}

/* run n ticks of 10 ms at a constant motion, sum mouse output */
static double g_up[3] = { 1, 0, 0 };   /* up vector used by run() */

static void run(g7_gyro_t *g, const g7_gyro_cfg_t *c, int n, double yaw, double pitch,
                double roll, const g7_input_t *in, uint8_t layer, uint8_t req,
                long *sx, long *sy)
{
    int16_t raw[6];
    mk(raw, yaw, pitch, roll, g_up[0], g_up[1], g_up[2]);
    *sx = *sy = 0;
    for (int i = 0; i < n; i++) {
        g7_output_t o;
        memset(&o, 0, sizeof o);
        g7_gyro_tick(g, c, raw, 10, in, layer, req, &o);
        *sx += o.mouse_dx;
        *sy += o.mouse_dy;
    }
}

static void fresh(g7_gyro_t *g)
{
    g7_gyro_init(g);
    g->bias_valid = 1;   /* zero bias, as if learned */
    g->bias_src = G7_BIAS_LEARNED;
}

/* Hand acceleration during a turn must not swing the player-space X gain. */
static long turn_with_burst(double burst_g)
{
    g7_gyro_t g; fresh(&g);
    g7_gyro_cfg_t c = { G7_GYRO_MOUSE, G7_GACT_ALWAYS, 0xFF, G7_GSPACE_PLAYER,
                        25, 0, 0, 100, 0, 0, 0 };
    g7_input_t in; memset(&in, 0, sizeof in);
    /* held fairly upright and swept mostly about the front-back (roll)
     * axis: that axis is ~64 deg from gravity, so X = 1.41 x projection and
     * the gravity estimate matters (near-vertical turns hit the cap) */
    const double ux = 0.9, uz = 0.436;
    int16_t raw[6];
    /* settle gravity while still */
    mk(raw, 0, 0, 0, ux, 0, uz);
    for (int i = 0; i < 50; i++) { g7_output_t o; memset(&o, 0, sizeof o); g7_gyro_tick(&g, &c, raw, 10, &in, 0, 0, &o); }
    long sx = 0;
    for (int i = 0; i < 40; i++) {
        /* 200 deg/s roll; hand acceleration along the controller's face */
        double b = (i >= 10 && i < 30) ? burst_g : 0.0;  /* 200 ms burst */
        mk(raw, 0, 0, 200, ux - uz * b, 0, uz + ux * b);
        g7_output_t o; memset(&o, 0, sizeof o);
        g7_gyro_tick(&g, &c, raw, 10, &in, 0, 0, &o);
        sx += o.mouse_dx;
    }
    return sx;
}

static void test_gravity_gate(void)
{
    long clean = turn_with_burst(0.0), burst = turn_with_burst(0.4), big = turn_with_burst(0.7);
    printf("gravity gate: clean %ld burst0.4 %ld burst0.7 %ld\n", clean, burst, big);
    CHECK(NEAR(clean, 491, 15));        /* 80 deg x 0.436 x 1.41 x 10 counts */
    CHECK(NEAR(burst, clean, clean / 33));          /* within 3 % */
    CHECK(NEAR(big, clean, clean / 33));
    /* a real tilt while still is followed quickly (~1/8 per tick) */
    g7_gyro_t g; fresh(&g);
    g7_gyro_cfg_t c = { G7_GYRO_MOUSE, G7_GACT_ALWAYS, 0xFF, G7_GSPACE_PLAYER,
                        25, 0, 0, 100, 0, 0, 0 };
    g7_input_t in; memset(&in, 0, sizeof in);
    int16_t raw[6];
    mk(raw, 0, 0, 0, 1, 0, 0);
    for (int i = 0; i < 20; i++) { g7_output_t o; memset(&o, 0, sizeof o); g7_gyro_tick(&g, &c, raw, 10, &in, 0, 0, &o); }
    mk(raw, 0, 0, 0, 0.6, 0, 0.8);
    for (int i = 0; i < 30; i++) { g7_output_t o; memset(&o, 0, sizeof o); g7_gyro_tick(&g, &c, raw, 10, &in, 0, 0, &o); }
    CHECK(NEAR(g.grav[2] / 16, (int)(0.8 * 8192), 200));
}

static void test_factory(void)
{
    /* this unit's backup EEPROM 0x1820 (notes/20 §3) */
    static const uint8_t rec[14] = { 0x22, 0x00, 0x63, 0x00, 0xf5, 0x03, 0x00, 0x00,
                                     0xfe, 0xff, 0x00, 0x00, 0x68, 0x67 };
    g7_gyro_t g; g7_gyro_init(&g);
    CHECK(g7_gyro_seed_factory(&g, rec) == 1);
    CHECK(g.bias_valid && g.bias_src == G7_BIAS_FACTORY);
    /* stock order GY, GZ, GX -> our raw order GX, GY, GZ */
    CHECK(g.bias[0] == 0 && g.bias[1] == 0 && g.bias[2] == -2 * 16);
    CHECK(g.acc_off[0] == 99 && g.acc_off[1] == 34 && g.acc_off[2] == 1013);
    /* bad magic / implausible: nothing applied */
    uint8_t bad[14]; memcpy(bad, rec, 14); bad[13] = 0;
    g7_gyro_t h; g7_gyro_init(&h);
    CHECK(g7_gyro_seed_factory(&h, bad) == 0 && !h.bias_valid);
    memcpy(bad, rec, 14); bad[8] = 0x00; bad[9] = 0x10;     /* GZ 4096 */
    CHECK(g7_gyro_seed_factory(&h, bad) == -1 && !h.bias_valid && h.acc_off[2] == 0);
    /* distinct gyro offsets land on the right axes */
    memcpy(bad, rec, 14);
    bad[6] = 5; bad[7] = 0; bad[8] = 7; bad[9] = 0; bad[10] = 0xfd; bad[11] = 0xff;  /* GY 5 GZ 7 GX -3 */
    CHECK(g7_gyro_seed_factory(&h, bad) == 1);
    CHECK(h.bias[0] == -3 * 16 && h.bias[1] == 5 * 16 && h.bias[2] == 7 * 16);

    /* seeded: the raw offset gives no motion from the first sample */
    g7_gyro_cfg_t c = { G7_GYRO_MOUSE, G7_GACT_ALWAYS, 0xFF, G7_GSPACE_LOCAL_YAW,
                        25, 0, 0, 100, 0, 0, 0 };
    g7_input_t in; memset(&in, 0, sizeof in);
    int16_t raw[6];
    mk(raw, 0, 0, 0, 1, 0, 0);
    raw[0] = -3; raw[1] = 5; raw[2] = 7;
    long dx = 0;
    for (int i = 0; i < 50; i++) {
        g7_output_t o; memset(&o, 0, sizeof o);
        g7_gyro_tick(&h, &c, raw, 10, &in, 0, 0, &o);
        dx += o.mouse_dx < 0 ? -o.mouse_dx : o.mouse_dx;
    }
    CHECK(dx == 0);
    /* a stale factory seed (true bias 25 LSB away) is replaced by the first
     * still window, even though that exceeds the learned-drift limit
     * (step > the 28 LSB window spread, so a fresh window starts) */
    raw[0] = 37;
    for (int i = 0; i < 101; i++) {
        g7_output_t o; memset(&o, 0, sizeof o);
        g7_gyro_tick(&h, &c, raw, 10, &in, 0, 0, &o);
    }
    CHECK(h.bias_src == G7_BIAS_LEARNED && h.bias[0] == 37 * 16);
    /* ...after which a 25 LSB jump is no longer learned */
    raw[0] = 62;
    for (int i = 0; i < 300; i++) {
        g7_output_t o; memset(&o, 0, sizeof o);
        g7_gyro_tick(&h, &c, raw, 10, &in, 0, 0, &o);
    }
    CHECK(h.bias[0] == 37 * 16);
    /* accel offsets: factory-level pose reads as exactly face up */
    g7_gyro_t a; g7_gyro_init(&a);
    CHECK(g7_gyro_seed_factory(&a, rec) == 1);
    mk(raw, 0, 0, 0, 0, 0, 0);
    raw[3] = 8192 + 99; raw[4] = 34; raw[5] = 1013;
    g7_output_t o; memset(&o, 0, sizeof o);
    g7_gyro_tick(&a, &c, raw, 10, &in, 0, 0, &o);
    CHECK(a.grav[0] == 8192 * 16 && a.grav[1] == 0 && a.grav[2] == 0);
}

static void test_math(void)
{
    CHECK(g7_gyro_isqrt(0) == 0);
    CHECK(g7_gyro_isqrt(1) == 1);
    CHECK(g7_gyro_isqrt(4096u * 4096u) == 4096);
    CHECK(g7_gyro_isqrt(99) == 9);
    CHECK(g7_gyro_isqrt(4000000000u) == 63245);
    CHECK(g7_gyro_curve(2048, 256) == 2048);         /* e = 1 */
    CHECK(g7_gyro_curve(2048, 512) == 1024);         /* e = 2 */
    CHECK(g7_gyro_curve(2048, 768) == 512);          /* e = 3 */
    CHECK(NEAR(g7_gyro_curve(2048, 128), 2896, 2));  /* sqrt(.5) */
    CHECK(g7_gyro_curve(4096, 400) == 4096);
    CHECK(g7_gyro_curve(0, 400) == 0);
    int a = g7_gyro_curve(2048, 384);                /* e = 1.5, between */
    CHECK(a < 2048 && a > 1024);
}

static void test_bias(void)
{
    g7_gyro_t g;
    g7_gyro_init(&g);
    g7_gyro_cfg_t c = mouse_cfg();
    g7_input_t in; memset(&in, 0, sizeof in);
    int16_t raw[6];
    mk(raw, 0, 0, 0, 1, 0, 0);
    raw[0] = 20; raw[1] = -15; raw[2] = 7;           /* bias, ~1.4 deg/s */
    g7_output_t o;
    for (int i = 0; i < 99; i++) { memset(&o, 0, sizeof o); g7_gyro_tick(&g, &c, raw, 10, &in, 0, 0, &o); }
    CHECK(!g.bias_valid);
    memset(&o, 0, sizeof o); g7_gyro_tick(&g, &c, raw, 10, &in, 0, 0, &o);
    CHECK(g.bias_valid);
    CHECK(g.bias[0] == 20 * 16 && g.bias[1] == -15 * 16 && g.bias[2] == 7 * 16);
    long sx = 0, sy = 0;
    for (int i = 0; i < 100; i++) {
        memset(&o, 0, sizeof o); g7_gyro_tick(&g, &c, raw, 10, &in, 0, 0, &o);
        sx += o.mouse_dx; sy += o.mouse_dy;
    }
    CHECK(sx == 0 && sy == 0);
    /* a steady slow turn (10 deg/s) must not be learned as bias */
    int16_t t[6]; memcpy(t, raw, sizeof t);
    t[0] = (int16_t)(20 - 143);
    for (int i = 0; i < 300; i++) { memset(&o, 0, sizeof o); g7_gyro_tick(&g, &c, t, 10, &in, 0, 0, &o); }
    CHECK(g.bias[0] == 20 * 16);
    /* noisy (hand-held) samples never update */
    for (int i = 0; i < 300; i++) {
        t[0] = (int16_t)(20 + ((i & 1) ? 40 : -40));
        memset(&o, 0, sizeof o); g7_gyro_tick(&g, &c, t, 10, &in, 0, 0, &o);
    }
    CHECK(g.bias[0] == 20 * 16);

    /* explicit zero: still -> ok; moved -> -1 and bias unchanged */
    g7_gyro_zero(&g, 300);
    mk(raw, 0, 0, 0, 1, 0, 0); raw[0] = 5; raw[1] = 6; raw[2] = -3;
    long dx = 0;
    for (int i = 0; i < 300; i++) { memset(&o, 0, sizeof o); g7_gyro_tick(&g, &c, raw, 10, &in, 0, 0, &o); dx += o.mouse_dx; }
    CHECK(g.zero_result == 1);
    CHECK(g.bias[0] == 5 * 16 && g.bias[2] == -3 * 16);
    CHECK(dx == 0);
    g7_gyro_zero(&g, 300);
    for (int i = 0; i < 300; i++) {
        raw[0] = (int16_t)(i < 150 ? 5 : 900);
        memset(&o, 0, sizeof o); g7_gyro_tick(&g, &c, raw, 10, &in, 0, 0, &o);
    }
    CHECK(g.zero_result == -1);
    CHECK(g.bias[0] == 5 * 16);
}

static void test_mouse(void)
{
    g7_gyro_t g; fresh(&g);
    g7_gyro_cfg_t c = mouse_cfg();
    g7_input_t in; memset(&in, 0, sizeof in);
    long sx, sy;
    /* 100 deg/s right for 1 s = 100 deg; 2.5 x 4 = 10 counts/deg -> 1000 */
    run(&g, &c, 100, 100, 0, 0, &in, 0, 0, &sx, &sy);
    CHECK(NEAR(sx, 1000, 15)); CHECK(sy == 0);
    run(&g, &c, 100, -100, 0, 0, &in, 0, 0, &sx, &sy);
    CHECK(NEAR(sx, -1000, 15));
    /* pitch up -> cursor up (negative dy) */
    run(&g, &c, 100, 0, 50, 0, &in, 0, 0, &sx, &sy);
    CHECK(sx == 0); CHECK(NEAR(sy, -500, 10));
    /* ratio 50 % */
    c.p4 = 50;
    run(&g, &c, 100, 0, 50, 0, &in, 0, 0, &sx, &sy);
    CHECK(NEAR(sy, -250, 6));
    c.p4 = 100;
    /* inverts */
    c.flags = G7_GYRO_INV_X | G7_GYRO_INV_Y;
    run(&g, &c, 100, 100, 50, 0, &in, 0, 0, &sx, &sy);
    CHECK(sx < -900 && sy > 400);
    c.flags = 0;
    /* slow motion keeps sub-count precision: 1 deg/s for 2 s = 2 deg = 20
     * (fresh state: a zero-spread constant rate would be learned as bias) */
    fresh(&g);
    run(&g, &c, 200, 1, 0, 0, &in, 0, 0, &sx, &sy);
    CHECK(NEAR(sx, 20, 2));
    /* tightening 1.2 deg/s: scales with speed below, no loss above */
    c.p3 = 12;
    fresh(&g);
    run(&g, &c, 99, 0.6, 0, 0, &in, 0, 0, &sx, &sy);  /* < 1 s still window */
    CHECK(NEAR(sx, 2, 1));                  /* 0.56 deg x 0.47 x 10 */
    run(&g, &c, 100, 5, 0, 0, &in, 0, 0, &sx, &sy);
    CHECK(NEAR(sx, 50, 2));                 /* 5 deg/s: full gain */
    run(&g, &c, 100, 100, 0, 0, &in, 0, 0, &sx, &sy);
    CHECK(NEAR(sx, 1000, 15));
    c.p3 = 0;
    /* boost +20 % reached at 80 deg/s (p5 0 = default), linear from 0 */
    c.p2 = 20;
    run(&g, &c, 100, 160, 0, 0, &in, 0, 0, &sx, &sy);
    CHECK(NEAR(sx, 1920, 25));              /* 160 deg x 10 x 1.2 */
    run(&g, &c, 100, 40, 0, 0, &in, 0, 0, &sx, &sy);
    CHECK(NEAR(sx, 440, 8));                /* x1.1 */
    fresh(&g);
    run(&g, &c, 100, 4, 0, 0, &in, 0, 0, &sx, &sy);
    CHECK(NEAR(sx, 40, 2));                 /* ~x1.01 */
    c.p5 = 160;
    run(&g, &c, 100, 80, 0, 0, &in, 0, 0, &sx, &sy);
    CHECK(NEAR(sx, 880, 12));               /* half way: x1.1 */
    c.p2 = 0; c.p5 = 0;
    /* sniper ~0.4 */
    run(&g, &c, 100, 100, 0, 0, &in, 0, G7_GREQ_SNIPER, &sx, &sy);
    CHECK(NEAR(sx, 398, 10));
    /* local roll space uses roll */
    c.space = G7_GSPACE_LOCAL_ROLL;
    run(&g, &c, 100, 100, 0, 50, &in, 0, 0, &sx, &sy);
    CHECK(NEAR(sx, 500, 10));
    /* yaw+roll (WORLD, default): |(yaw, roll)| when they agree, any grip */
    c.space = G7_GSPACE_WORLD;
    fresh(&g);
    run(&g, &c, 100, 100, 0, 0, &in, 0, 0, &sx, &sy);       /* yaw */
    CHECK(NEAR(sx, 1000, 20));
    run(&g, &c, 100, 0, 0, 100, &in, 0, 0, &sx, &sy);       /* face up, roll: counts in full */
    CHECK(NEAR(sx, 1000, 20));
    run(&g, &c, 100, 60, 0, 80, &in, 0, 0, &sx, &sy);       /* mix: not 1400 */
    CHECK(NEAR(sx, 1000, 20));
    run(&g, &c, 100, -60, 0, -80, &in, 0, 0, &sx, &sy);
    CHECK(NEAR(sx, -1000, 20));
    run(&g, &c, 100, 100, 0, -100, &in, 0, 0, &sx, &sy);    /* opposing: nothing */
    CHECK(NEAR(sx, 0, 2));
    run(&g, &c, 100, 80, 0, -60, &in, 0, 0, &sx, &sy);      /* 20/140 x 100 deg/s */
    CHECK(NEAR(sx, 143, 10));
    /* player space: turn about gravity, never more than |(yaw, roll)| */
    c.space = G7_GSPACE_PLAYER;
    fresh(&g);
    run(&g, &c, 100, 100, 0, 0, &in, 0, 0, &sx, &sy);       /* face up, yaw */
    CHECK(NEAR(sx, 1000, 20));
    run(&g, &c, 100, 0, 0, 100, &in, 0, 0, &sx, &sy);       /* face up, roll: none */
    CHECK(NEAR(sx, 0, 2));
    g_up[0] = 0.6; g_up[1] = 0; g_up[2] = 0.8;               /* held tilted back */
    fresh(&g);
    run(&g, &c, 100, 60, 0, 80, &in, 0, 0, &sx, &sy);       /* 100 deg/s about gravity */
    CHECK(NEAR(sx, 1000, 25));                              /* (yaw+roll would be 1400) */
    run(&g, &c, 100, -60, 0, -80, &in, 0, 0, &sx, &sy);
    CHECK(NEAR(sx, -1000, 25));
    run(&g, &c, 100, 0, 0, 100, &in, 0, 0, &sx, &sy);       /* roll only: relaxed */
    CHECK(NEAR(sx, 1000, 25));                              /* 0.8 x 1.41 > 1: capped at |roll| */
    g_up[0] = 1; g_up[1] = 0; g_up[2] = 0;
    c.space = G7_GSPACE_LOCAL_YAW;
    /* soft smoothing 2 deg/s: slow motion averaged (same total), fast raw */
    c.p6 = 20;
    fresh(&g);
    run(&g, &c, 100, 0.8, 0, 0, &in, 0, 0, &sx, &sy);
    CHECK(NEAR(sx, 8, 2));
    run(&g, &c, 100, 100, 0, 0, &in, 0, 0, &sx, &sy);
    CHECK(NEAR(sx, 1000, 15));
    {   /* alternating +-1.5 deg/s tremor at 100 Hz is averaged away */
        fresh(&g);
        long ax = 0;
        for (int i = 0; i < 200; i++) {
            int16_t raw[6]; mk(raw, (i & 1) ? 0.9 : -0.9, 0, 0, 1, 0, 0);
            g7_output_t o; memset(&o, 0, sizeof o);
            g7_gyro_tick(&g, &c, raw, 10, &in, 0, 0, &o);
            ax += o.mouse_dx < 0 ? -o.mouse_dx : o.mouse_dx;
        }
        CHECK(ax <= 2);
    }
    c.p6 = 0;
    /* mouse adds to remapped cursor deltas */
    {
        int16_t raw[6]; mk(raw, 100, 0, 0, 1, 0, 0);
        g7_output_t o; memset(&o, 0, sizeof o); o.mouse_dx = 8;
        g7_gyro_tick(&g, &c, raw, 10, &in, 0, 0, &o);
        CHECK(o.mouse_dx == 18);
    }
}

static void test_activation(void)
{
    g7_gyro_t g; fresh(&g);
    g7_gyro_cfg_t c = mouse_cfg();
    g7_input_t in; memset(&in, 0, sizeof in);
    long sx, sy;
    c.btn = G7_BTN_L4;
    /* ALWAYS: held = clutch */
    in.buttons = G7_BIT(G7_BTN_L4);
    run(&g, &c, 50, 100, 0, 0, &in, 0, 0, &sx, &sy); CHECK(sx == 0);
    in.buttons = 0;
    run(&g, &c, 50, 100, 0, 0, &in, 0, 0, &sx, &sy); CHECK(sx > 400);
    /* HOLD */
    c.act = G7_GACT_HOLD;
    run(&g, &c, 50, 100, 0, 0, &in, 0, 0, &sx, &sy); CHECK(sx == 0);
    in.buttons = G7_BIT(G7_BTN_L4);
    run(&g, &c, 50, 100, 0, 0, &in, 0, 0, &sx, &sy); CHECK(sx > 400);
    /* TOGGLE: one press on, next press off */
    c.act = G7_GACT_TOGGLE; in.buttons = 0; g.toggled = 0;
    run(&g, &c, 5, 100, 0, 0, &in, 0, 0, &sx, &sy); CHECK(sx == 0);
    in.buttons = G7_BIT(G7_BTN_L4);
    run(&g, &c, 5, 100, 0, 0, &in, 0, 0, &sx, &sy);
    in.buttons = 0;
    run(&g, &c, 50, 100, 0, 0, &in, 0, 0, &sx, &sy); CHECK(sx > 400);
    in.buttons = G7_BIT(G7_BTN_L4);
    run(&g, &c, 5, 100, 0, 0, &in, 0, 0, &sx, &sy);
    in.buttons = 0;
    run(&g, &c, 50, 100, 0, 0, &in, 0, 0, &sx, &sy); CHECK(sx == 0);
    /* ADS LT > 30 % */
    c.act = G7_GACT_ADS_LT;
    in.lt = 70; run(&g, &c, 50, 100, 0, 0, &in, 0, 0, &sx, &sy); CHECK(sx == 0);
    in.lt = 200; run(&g, &c, 50, 100, 0, 0, &in, 0, 0, &sx, &sy); CHECK(sx > 400);
    in.lt = 0;
    /* SHIFT layer */
    c.act = G7_GACT_SHIFT;
    run(&g, &c, 50, 100, 0, 0, &in, 0, 0, &sx, &sy); CHECK(sx == 0);
    run(&g, &c, 50, 100, 0, 0, &in, 2, 0, &sx, &sy); CHECK(sx > 400);
    /* remap requests: ENABLE forces on, CLUTCH wins */
    run(&g, &c, 50, 100, 0, 0, &in, 0, G7_GREQ_ENABLE, &sx, &sy); CHECK(sx > 400);
    run(&g, &c, 50, 100, 0, 0, &in, 2, G7_GREQ_CLUTCH | G7_GREQ_ENABLE, &sx, &sy); CHECK(sx == 0);
    /* OFF mode and zeroing never output */
    c.act = G7_GACT_ALWAYS; c.mode = G7_GYRO_OFF;
    run(&g, &c, 50, 100, 0, 0, &in, 0, 0, &sx, &sy); CHECK(sx == 0);
    c.mode = G7_GYRO_MOUSE;
    g7_gyro_zero(&g, 50);
    run(&g, &c, 50, 100, 0, 0, &in, 0, 0, &sx, &sy); CHECK(sx == 0);
    CHECK(g.zero_result == 1);   /* constant rate = still (no spread): accepted */
    /* NULL sample: nothing */
    g7_output_t o; memset(&o, 0, sizeof o);
    g7_gyro_tick(&g, &c, NULL, 10, &in, 0, 0, &o);
    CHECK(o.mouse_dx == 0);
}

static void stick_once(g7_gyro_t *g, const g7_gyro_cfg_t *c, double yaw, double pitch,
                       g7_output_t *o)
{
    g7_input_t in; memset(&in, 0, sizeof in);
    int16_t raw[6]; mk(raw, yaw, pitch, 0, 1, 0, 0);
    memset(o, 0, sizeof *o);
    g7_gyro_tick(g, c, raw, 10, &in, 0, 0, o);
}

static void test_stick(void)
{
    g7_gyro_t g; fresh(&g);
    /* RSTICK, gain 100 % (25*4), no adz, vmax 50+3*50 = 200 deg/s, exp 1 */
    g7_gyro_cfg_t c = { G7_GYRO_RSTICK, G7_GACT_ALWAYS, 0xFF, G7_GSPACE_LOCAL_YAW,
                        25, 0, 50, 50, 0, 0, 0 };
    g7_output_t o;
    stick_once(&g, &c, 300, 0, &o);  CHECK(NEAR(o.rx, 2047, 4)); CHECK(o.ry == 0);
    stick_once(&g, &c, 100, 0, &o);  CHECK(NEAR(o.rx, 1023, 8));
    stick_once(&g, &c, 0, 100, &o);  CHECK(NEAR(o.ry, 1023, 8)); CHECK(o.rx == 0);
    stick_once(&g, &c, -100, 0, &o); CHECK(NEAR(o.rx, -1023, 8));
    stick_once(&g, &c, 0.5, 0, &o);  CHECK(o.rx == 0);           /* noise gate */
    /* exponent 2: half speed -> quarter */
    c.p4 = 100;
    stick_once(&g, &c, 100, 0, &o);  CHECK(NEAR(o.rx, 512, 8));
    c.p4 = 50;
    /* anti-deadzone 35 % (p2 = 100): tiny motion jumps past it */
    c.p2 = 100;
    stick_once(&g, &c, 3, 0, &o);    CHECK(o.rx > 700 && o.rx < 800);
    c.p2 = 0;
    /* LSTICK adds to the physical stick and clamps */
    c.mode = G7_GYRO_LSTICK;
    {
        g7_input_t in; memset(&in, 0, sizeof in);
        int16_t raw[6]; mk(raw, 300, 0, 0, 1, 0, 0);
        memset(&o, 0, sizeof o); o.lx = 1500;
        g7_gyro_tick(&g, &c, raw, 10, &in, 0, 0, &o);
        CHECK(o.lx == 2047 && o.rx == 0);
    }
}

static void dpad_at(g7_gyro_t *g, const g7_gyro_cfg_t *c, double pitch_deg, double roll_deg,
                    int ticks, g7_output_t *o)
{
    /* up vector after nose-up p and roll-right r (small, composed) */
    double p = pitch_deg * 3.14159265 / 180, r = roll_deg * 3.14159265 / 180;
    double ux = __builtin_cos(p) * __builtin_cos(r);
    double uz = __builtin_sin(p);
    double uy = -__builtin_sin(r) * __builtin_cos(p);
    g7_input_t in; memset(&in, 0, sizeof in);
    int16_t raw[6]; mk(raw, 0, 0, 0, ux, uy, uz);
    for (int i = 0; i < ticks; i++) {
        memset(o, 0, sizeof *o);
        g7_gyro_tick(g, c, raw, 10, &in, 0, 0, o);
    }
}

#define DU G7_BIT(G7_BTN_DPAD_UP)
#define DD G7_BIT(G7_BTN_DPAD_DOWN)
#define DL G7_BIT(G7_BTN_DPAD_LEFT)
#define DR G7_BIT(G7_BTN_DPAD_RIGHT)

static void test_dpad(void)
{
    g7_gyro_t g; fresh(&g);
    /* pitch engage 15 deg (p1 25), roll 18 deg (p2 45), hyst 2.4 (p3 12), 8-way */
    g7_gyro_cfg_t c = { G7_GYRO_DPAD, G7_GACT_ALWAYS, 0xFF, G7_GSPACE_WORLD,
                        25, 45, 12, 75, 0, 0, 0 };
    g7_output_t o;
    dpad_at(&g, &c, 0, 0, 30, &o);   CHECK(o.gamepad_buttons == 0);   /* ref */
    dpad_at(&g, &c, 10, 0, 40, &o);  CHECK(o.gamepad_buttons == 0);
    dpad_at(&g, &c, 17, 0, 40, &o);  CHECK(o.gamepad_buttons == DU);
    dpad_at(&g, &c, 13.5, 0, 40, &o); CHECK(o.gamepad_buttons == DU); /* hysteresis */
    dpad_at(&g, &c, 11, 0, 40, &o);  CHECK(o.gamepad_buttons == 0);
    dpad_at(&g, &c, -17, 0, 40, &o); CHECK(o.gamepad_buttons == DD);
    dpad_at(&g, &c, 0, 20, 40, &o);  CHECK(o.gamepad_buttons == DR);
    dpad_at(&g, &c, 0, -20, 40, &o); CHECK(o.gamepad_buttons == DL);
    dpad_at(&g, &c, 17, 20, 40, &o); CHECK(o.gamepad_buttons == (DU | DR));
    c.p4 = 40;   /* 4-way: only the dominant axis */
    dpad_at(&g, &c, 25, 19, 40, &o); CHECK(o.gamepad_buttons == DU);
    dpad_at(&g, &c, 16, 30, 40, &o); CHECK(o.gamepad_buttons == DR);
    /* invert Y swaps up/down */
    c.flags = G7_GYRO_INV_Y;
    dpad_at(&g, &c, 0, 0, 40, &o);
    dpad_at(&g, &c, 17, 0, 40, &o);  CHECK(o.gamepad_buttons == DD);
    c.flags = 0;
    /* reference follows re-activation: start tilted, that is neutral */
    g7_gyro_t h; fresh(&h);
    dpad_at(&h, &c, 30, 0, 40, &o);  CHECK(o.gamepad_buttons == 0);
    dpad_at(&h, &c, 48, 0, 40, &o);  CHECK(o.gamepad_buttons == DU);
}

/* FIFO-fed ticks (notes/30): the mean rate over dt_us must integrate like the
 * ms ticks - the same rotation split into odd sub-ms windows gives the same
 * total mouse motion, and g7_gyro_tick(dt_ms) == g7_gyro_tick_us(dt_ms*1000). */
static void test_tick_us(void)
{
    g7_gyro_cfg_t c = mouse_cfg();
    g7_input_t in; memset(&in, 0, sizeof in);
    int16_t raw[6];
    mk(raw, 90, -40, 0, 1, 0, 0);
    g7_gyro_t a, b; fresh(&a); fresh(&b);
    long ax = 0, ay = 0, bx = 0, by = 0;
    for (int i = 0; i < 100; i++) {          /* 1 s of 10 ms ticks */
        g7_output_t o; memset(&o, 0, sizeof o);
        g7_gyro_tick(&a, &c, raw, 10, &in, 0, 0, &o);
        ax += o.mouse_dx; ay += o.mouse_dy;
        memset(&o, 0, sizeof o);
        g7_gyro_tick_us(&b, &c, raw, 10000u, &in, 0, 0, &o);
        bx += o.mouse_dx; by += o.mouse_dy;
    }
    CHECK(ax == bx && ay == by);
    CHECK(ax > 0 && ay != 0);
    /* same 1 s as 96 ticks of 10 FIFO samples at 960 Hz (10417 us) */
    g7_gyro_t f; fresh(&f);
    long fx = 0, fy = 0;
    for (int i = 0; i < 96; i++) {
        g7_output_t o; memset(&o, 0, sizeof o);
        g7_gyro_tick_us(&f, &c, raw, 10417u, &in, 0, 0, &o);
        fx += o.mouse_dx; fy += o.mouse_dy;
    }
    CHECK(NEAR(fx, ax, 2) && NEAR(fy, ay, 2));
    /* and as uneven windows (3..17 samples) summing to 1 s */
    g7_gyro_t u; fresh(&u);
    long ux2 = 0, uy2 = 0;
    unsigned left = 960u, k = 0;
    while (left) {
        unsigned m = 3u + (k++ * 7u) % 15u;
        if (m > left) m = left;
        left -= m;
        g7_output_t o; memset(&o, 0, sizeof o);
        g7_gyro_tick_us(&u, &c, raw, (uint32_t)(m * 1000000u / 960u), &in, 0, 0, &o);
        ux2 += o.mouse_dx; uy2 += o.mouse_dy;
    }
    CHECK(NEAR(ux2, ax, 3) && NEAR(uy2, ay, 3));
}

/* Loop-rate independence (notes/30): the still-bias window, `imu zero`, the
 * gravity filter and the smoothing window are in time, so 4 ms ticks behave
 * like 10 ms ticks. */
static void test_rate_independent(void)
{
    g7_gyro_cfg_t off = { G7_GYRO_OFF, 0, 0xFF, 0, 0, 0, 0, 0, 0, 0, 0 };
    g7_input_t in; memset(&in, 0, sizeof in);
    int16_t raw[6];
    mk(raw, 0, 0, 0, 1, 0, 0);
    raw[0] = 20; raw[1] = -12; raw[2] = 7;        /* a still bias */
    /* bias learned after 1 s of stillness, not after 100 ticks */
    g7_gyro_t g; g7_gyro_init(&g);
    int t_learn = -1;
    for (int i = 0; i < 400 && t_learn < 0; i++) {
        g7_output_t o; memset(&o, 0, sizeof o);
        g7_gyro_tick_us(&g, &off, raw, 4000u, &in, 0, 0, &o);
        if (g.bias_valid) t_learn = (i + 1) * 4;
    }
    CHECK(t_learn >= 1000 && t_learn <= 1004);
    CHECK(g.bias[0] == 20 * 16 && g.bias[1] == -12 * 16 && g.bias[2] == 7 * 16);
    /* `imu zero` (300 x 10 ms) takes 3 s at 4 ms ticks */
    g7_gyro_zero(&g, 300);
    int t_zero = -1;
    for (int i = 0; i < 1000 && t_zero < 0; i++) {
        g7_output_t o; memset(&o, 0, sizeof o);
        g7_gyro_tick_us(&g, &off, raw, 4000u, &in, 0, 0, &o);
        if (g.zero_result != 0) t_zero = (i + 1) * 4;
    }
    CHECK(t_zero == 3000 && g.zero_result == 1);
    /* gravity: tilt 90 deg while still; after 200 ms both tick rates have
     * moved the estimate the same way (time constant 80 ms) */
    g7_gyro_t a, b; fresh(&a); fresh(&b);
    int16_t up[6], side[6];
    mk(up, 0, 0, 0, 1, 0, 0);
    mk(side, 0, 0, 0, 0, 0, 1);
    for (int i = 0; i < 10; i++) {
        g7_output_t o; memset(&o, 0, sizeof o);
        g7_gyro_tick(&a, &off, up, 10, &in, 0, 0, &o);
        g7_gyro_tick(&b, &off, up, 10, &in, 0, 0, &o);
    }
    for (int i = 0; i < 20; i++) {
        g7_output_t o; memset(&o, 0, sizeof o);
        g7_gyro_tick(&a, &off, side, 10, &in, 0, 0, &o);
    }
    for (int i = 0; i < 50; i++) {
        g7_output_t o; memset(&o, 0, sizeof o);
        g7_gyro_tick_us(&b, &off, side, 4000u, &in, 0, 0, &o);
    }
    int32_t fa = a.grav[2] / 16, fb = b.grav[2] / 16;   /* user-frame z: toward +8192 */
    CHECK(fa > 6000 && fb > 6000 && fa < 8192);
    CHECK(NEAR(fa, fb, 400));
    /* smoothing: a steady slow turn gives the same motion per second */
    g7_gyro_cfg_t c = mouse_cfg();
    c.p6 = 200;                                  /* 20 deg/s: slow turns smoothed */
    int16_t turn[6];
    mk(turn, 8, 0, 0, 1, 0, 0);
    g7_gyro_t m10, m4; fresh(&m10); fresh(&m4);
    long x10 = 0, x4 = 0;
    for (int i = 0; i < 100; i++) {
        g7_output_t o; memset(&o, 0, sizeof o);
        g7_gyro_tick(&m10, &c, turn, 10, &in, 0, 0, &o);
        x10 += o.mouse_dx;
    }
    for (int i = 0; i < 250; i++) {
        g7_output_t o; memset(&o, 0, sizeof o);
        g7_gyro_tick_us(&m4, &c, turn, 4000u, &in, 0, 0, &o);
        x4 += o.mouse_dx;
    }
    CHECK(x10 > 0 && NEAR(x4, x10, 2));
}

int main(void)
{
    test_math();
    test_factory();
    test_gravity_gate();
    test_bias();
    test_mouse();
    test_activation();
    test_stick();
    test_dpad();
    test_tick_us();
    test_rate_independent();
    printf("test_gyro: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
