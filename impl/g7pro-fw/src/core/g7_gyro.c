/* Gyro lab engine (include/g7_gyro.h, notes/19).  Integer only: the target
 * has no FPU.  Physical constants are listed in notes/16 §6. */
#include "g7_gyro.h"

#define MDPS_PER_LSB      70       /* +-2000 dps range */
#define STILL_US          1000000u /* 1 s still window (was 100 ticks of 10 ms) */
#define STILL_GYRO_SPREAD 28       /* LSB, ~2 deg/s peak-to-peak */
#define STILL_ACC_SPREAD  200      /* LSB, ~0.025 g */
#define STILL_MAX_OFF     10       /* LSB, 0.7 deg/s: a slow steady turn is not bias */
#define ZERO_SPREAD       60       /* LSB, ~4 deg/s allowed during imu zero */
#define FACTORY_GYRO_MAX  300      /* LSB, 21 deg/s: larger factory offsets are bogus */
#define FACTORY_ACC_MAX   2000     /* LSB, 0.25 g */
#define BOOST_FULL_DEF    80       /* deg/s where the p2 boost is fully reached */
#define ACC_1G            8192     /* +-4 g range */
#define GRAV_DEV_MAX      2048     /* |a| off by > 0.25 g: hand acceleration, skip */
#define GRAV_DEV_STILL    500      /* ~0.06 g */
#define GRAV_STILL_LSB    286      /* 20 deg/s: below = "nearly still" for gravity */
#define GRAV_FREEZE_LSB   1429     /* 100 deg/s: above, gravity estimate frozen */
#define YAW_RELAX_Q8      361      /* player space relax factor 1.41 (Jibb Smart) */
#define STICK_GATE_D10    10       /* 1 deg/s noise gate in stick modes */
#define ADS_LT_THRESH     76       /* 30 % of 255 */

uint32_t g7_gyro_isqrt(uint32_t v)
{
    uint32_t r = 0, b = 1u << 30;
    while (b > v) b >>= 2;
    while (b) {
        if (v >= r + b) { v -= r + b; r = (r >> 1) + b; }
        else r >>= 1;
        b >>= 2;
    }
    return r;
}

static int32_t clampi(int32_t v, int32_t lo, int32_t hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

static int32_t iabs(int32_t v) { return v < 0 ? -v : v; }

/* v^e for v in [0,4096] (Q12), e in Q8 [0.5, 3]: blend between sqrt, v, v^2,
 * v^3 (exact at e = 0.5, 1, 2, 3). */
int32_t g7_gyro_curve(int32_t v, uint32_t e)
{
    v = clampi(v, 0, 4096);
    int32_t v2 = (v * v) >> 12;
    int32_t v3 = (v2 * v) >> 12;
    int32_t sq = (int32_t)g7_gyro_isqrt((uint32_t)v << 12);
    int32_t a, b, t;
    if (e <= 128u) return sq;
    if (e < 256u) { a = sq; b = v; t = (int32_t)(e - 128u) * 2; }
    else if (e < 512u) { a = v; b = v2; t = (int32_t)(e - 256u); }
    else if (e < 768u) { a = v2; b = v3; t = (int32_t)(e - 512u); }
    else return v3;
    return a + (((b - a) * t) >> 8);
}

/* sin in Q12 for 0..90 deg, argument in 0.1 deg (Bhaskara I:
 * sin x = 4x(180-x) / (40500 - x(180-x)), x in degrees). */
static int32_t sin_q12(int32_t d10)
{
    if (d10 <= 0) return 0;
    if (d10 >= 900) return 4096;
    int32_t p = d10 * (1800 - d10);         /* <= 810000 */
    return (4 * p) / ((4050000 - p) >> 12);
}

void g7_gyro_init(g7_gyro_t *g)
{
    uint8_t *p = (uint8_t *)g;
    for (unsigned i = 0; i < sizeof(*g); i++) p[i] = 0;
}

static int16_t rd16(const uint8_t *p)
{
    return (int16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

int g7_gyro_seed_factory(g7_gyro_t *g, const uint8_t rec[G7_IMU_FACTORY_LEN])
{
    if (!g || !rec || rec[12] != 0x68u || rec[13] != 0x67u) {
        return 0;
    }
    int16_t ay = rd16(rec), ax = rd16(rec + 2), az = rd16(rec + 4);
    int16_t gy = rd16(rec + 6), gz = rd16(rec + 8), gx = rd16(rec + 10);
    if (iabs(gx) > FACTORY_GYRO_MAX || iabs(gy) > FACTORY_GYRO_MAX || iabs(gz) > FACTORY_GYRO_MAX ||
        iabs(ax) > FACTORY_ACC_MAX || iabs(ay) > FACTORY_ACC_MAX || iabs(az) > FACTORY_ACC_MAX) {
        return -1;
    }
    g->bias[0] = gx * 16;
    g->bias[1] = gy * 16;
    g->bias[2] = gz * 16;
    g->bias_valid = 1;
    g->bias_src = G7_BIAS_FACTORY;
    g->acc_off[0] = ax;
    g->acc_off[1] = ay;
    g->acc_off[2] = az;
    return 1;
}

void g7_gyro_zero(g7_gyro_t *g, uint16_t ticks)
{
    g->zero_left_us = (uint32_t)(ticks ? ticks : 300u) * 10000u;
    g->zero_n = 0;
    g->zero_sum[0] = g->zero_sum[1] = g->zero_sum[2] = 0;
    g->zero_result = 0;
    g->still_n = 0;
}

static void still_reset(g7_gyro_t *g)
{
    g->still_n = 0;
    g->still_us = 0;
}

/* Windows are in time (dt_us per call), so the bias learner and `imu zero`
 * behave the same at any loop rate; at 10 ms ticks exactly as before. */
static void bias_feed(g7_gyro_t *g, const int16_t *raw, uint32_t dt_us)
{
    if (g->zero_left_us) {
        if (g->zero_n == 0) {
            for (int i = 0; i < 3; i++) g->still_min[i] = g->still_max[i] = raw[i];
        }
        for (int i = 0; i < 3; i++) {
            g->zero_sum[i] += raw[i];
            if (raw[i] < g->still_min[i]) g->still_min[i] = raw[i];
            if (raw[i] > g->still_max[i]) g->still_max[i] = raw[i];
        }
        g->zero_n++;
        if (g->zero_left_us > dt_us) {
            g->zero_left_us -= dt_us;
        } else {
            g->zero_left_us = 0;
            int ok = 1;
            for (int i = 0; i < 3; i++) {
                if (g->still_max[i] - g->still_min[i] > ZERO_SPREAD) ok = 0;
            }
            if (ok) {
                for (int i = 0; i < 3; i++) {
                    g->bias[i] = (g->zero_sum[i] * 16) / (int32_t)g->zero_n;
                }
                g->bias_valid = 1;
                g->bias_src = G7_BIAS_LEARNED;
            }
            g->zero_result = ok ? 1 : -1;
            still_reset(g);
        }
        return;
    }
    if (g->still_n == 0) {
        for (int i = 0; i < 3; i++) {
            g->still_min[i] = g->still_max[i] = raw[i];
            g->still_amin[i] = g->still_amax[i] = raw[3 + i];
            g->still_sum[i] = 0;
        }
    }
    for (int i = 0; i < 3; i++) {
        g->still_sum[i] += raw[i];
        if (raw[i] < g->still_min[i]) g->still_min[i] = raw[i];
        if (raw[i] > g->still_max[i]) g->still_max[i] = raw[i];
        if (raw[3 + i] < g->still_amin[i]) g->still_amin[i] = raw[3 + i];
        if (raw[3 + i] > g->still_amax[i]) g->still_amax[i] = raw[3 + i];
        if (g->still_max[i] - g->still_min[i] > STILL_GYRO_SPREAD ||
            g->still_amax[i] - g->still_amin[i] > STILL_ACC_SPREAD) {
            still_reset(g);
            return;
        }
    }
    g->still_n++;
    g->still_us += dt_us;
    if (g->still_us < STILL_US) return;
    /* a factory seed may be stale (temperature, age): the first still
     * window replaces it in full; after that only small drift is learned */
    int learned = g->bias_valid && g->bias_src == G7_BIAS_LEARNED;
    for (int i = 0; i < 3; i++) {
        int32_t mean16 = (g->still_sum[i] * 16) / (int32_t)g->still_n;
        if (learned && iabs(mean16 - g->bias[i]) > STILL_MAX_OFF * 16) {
            still_reset(g);
            return;
        }
    }
    for (int i = 0; i < 3; i++) {
        int32_t mean16 = (g->still_sum[i] * 16) / (int32_t)g->still_n;
        g->bias[i] = learned ? g->bias[i] + (mean16 - g->bias[i]) / 4 : mean16;
    }
    g->bias_valid = 1;
    g->bias_src = G7_BIAS_LEARNED;
    still_reset(g);
}

static int btn_held(const g7_gyro_cfg_t *c, const g7_input_t *in)
{
    return c->btn < G7_BTN_COUNT && (in->buttons & G7_BIT(c->btn)) != 0u;
}

static void up_unit(const g7_gyro_t *g, int32_t u[3])
{
    int32_t a0 = g->grav[0] >> 4, a1 = g->grav[1] >> 4, a2 = g->grav[2] >> 4;
    uint32_t n = g7_gyro_isqrt((uint32_t)(a0 * a0) + (uint32_t)(a1 * a1) + (uint32_t)(a2 * a2));
    if (n < 1000u) {            /* free fall / no data: assume face up */
        u[0] = 4096; u[1] = 0; u[2] = 0;
        return;
    }
    u[0] = (a0 * 4096) / (int32_t)n;
    u[1] = (a1 * 4096) / (int32_t)n;
    u[2] = (a2 * 4096) / (int32_t)n;
}

/* sin of the angle from (rx, rz) to (ux, uz), Q12 */
static int32_t tilt_sin(int32_t rx, int32_t rz, int32_t ux, int32_t uz)
{
    int32_t num = rx * uz - rz * ux;                        /* Q24 */
    int32_t den = (int32_t)(g7_gyro_isqrt((uint32_t)(rx * rx + rz * rz)) *
                            g7_gyro_isqrt((uint32_t)(ux * ux + uz * uz))) >> 12;
    if (den < 64) return 0;
    return clampi(num / den, -4096, 4096);
}

static void add_stick(int16_t *sx, int16_t *sy, int32_t x, int32_t y)
{
    *sx = (int16_t)clampi(*sx + x, -2048, 2047);
    *sy = (int16_t)clampi(*sy + y, -2048, 2047);
}

void g7_gyro_tick(g7_gyro_t *g, const g7_gyro_cfg_t *c, const int16_t *raw, uint32_t dt_ms,
                  const g7_input_t *in, uint8_t layer, uint8_t req, g7_output_t *out)
{
    if (dt_ms < 1u) dt_ms = 1u;
    if (dt_ms > 50u) dt_ms = 50u;
    g7_gyro_tick_us(g, c, raw, dt_ms * 1000u, in, layer, req, out);
}

void g7_gyro_tick_us(g7_gyro_t *g, const g7_gyro_cfg_t *c, const int16_t *raw, uint32_t dt_us,
                     const g7_input_t *in, uint8_t layer, uint8_t req, g7_output_t *out)
{
    if (!raw) return;
    if (dt_us < 100u) dt_us = 100u;
    if (dt_us > 50000u) dt_us = 50000u;

    bias_feed(g, raw, dt_us);

    /* bias-corrected raw gyro (gyro frame = user frame) */
    int32_t w[3];
    for (int i = 0; i < 3; i++) {
        w[i] = raw[i] - (g->bias_valid ? g->bias[i] / 16 : 0);
    }

    /* user-frame accel: (ax, ay, -az) */
    int32_t acc[3] = { raw[3] - g->acc_off[0], raw[4] - g->acc_off[1],
                       -((int32_t)raw[5] - g->acc_off[2]) };
    /* Gravity estimate.  The accelerometer also sees the hand's own
     * acceleration (flicks/stops: 0.3-0.7 g), which tilted "up" by up to
     * ~35 deg within 80 ms and swung the player-space X gain exactly while
     * accelerating (2026-12-23).  Follow the accel quickly only when nearly
     * still and |a| ~ 1 g; slowly while turning (a turn about gravity does
     * not move "up" anyway); not at all when |a| is clearly not 1 g.  D-pad
     * tilt keeps the fast filter for responsiveness. */
    {
        int32_t a0 = acc[0] >> 2, a1 = acc[1] >> 2, a2 = acc[2] >> 2;
        int32_t amag = (int32_t)g7_gyro_isqrt((uint32_t)(a0 * a0 + a1 * a1 + a2 * a2)) * 4;
        int32_t w0 = w[0] >> 2, w1 = w[1] >> 2, w2 = w[2] >> 2;
        int32_t wmag = (int32_t)g7_gyro_isqrt((uint32_t)(w0 * w0 + w1 * w1 + w2 * w2)) * 4;
        int32_t dev = iabs(amag - ACC_1G);
        int32_t div;
        if (!g->grav_valid || (c && c->mode == G7_GYRO_DPAD)) div = 8;
        else if (dev > GRAV_DEV_MAX) div = 0;
        else if (wmag < GRAV_STILL_LSB && dev < GRAV_DEV_STILL) div = 8;
        else if (wmag < GRAV_FREEZE_LSB) div = 64;
        else div = 0;                   /* fast motion: accel least trustworthy */
        /* div is in 10 ms ticks (time constant div x 10 ms): scaled by dt so the
         * filter has the same time constant at any loop rate; identical at 10 ms */
        for (int i = 0; i < 3; i++) {
            if (!g->grav_valid) g->grav[i] = acc[i] * 16;
            else if (div) {
                /* dt_us <= 50 ms < div x 10 ms (div >= 8): the step stays below 1 */
                int64_t d = (int64_t)(acc[i] * 16 - g->grav[i]) * (int64_t)dt_us;
                g->grav[i] += (int32_t)(d / ((int64_t)div * 10000));
            }
        }
        g->grav_valid = 1;
    }
    int32_t u[3];
    up_unit(g, u);
    int32_t yaw_r = -w[0];
    int32_t pitch_u = w[1];
    /* "right" as people actually turn a held controller (2026-12-22: a
     * left/right sweep is mostly rotation about the front-back axis, with
     * gz the same sign as gx) */
    int32_t roll_r = -w[2];
    /* Player space (Jibb Smart, GyroWiki): the turn about gravity, from the
     * yaw and roll axes, relaxed x1.41 and capped at |(yaw, roll)| so a turn
     * about a diagonal axis is never counted twice (yaw + roll overcounted
     * horizontal by up to 1.4x: 2026-12-23 "horizontal more pronounced"). */
    int32_t player_r, turn_r;
    {
        int32_t wy = (yaw_r * u[0] + roll_r * u[2]) / 4096;
        int32_t lim = (int32_t)g7_gyro_isqrt((uint32_t)(yaw_r * yaw_r) + (uint32_t)(roll_r * roll_r));
        int32_t mag = (iabs(wy) * YAW_RELAX_Q8) >> 8;
        if (mag > lim) mag = lim;
        player_r = wy < 0 ? -mag : mag;
        /* Yaw+roll ("WORLD", default): the whole |(yaw, roll)| when they
         * agree, fading to 0 as they oppose.  Player space scaled this
         * user's roll-driven sweeps by ~0.2 (face-up grip: gravity ~ along
         * the yaw axis), X gain 0.41 on average and swinging (notes/19).
         * |yaw|,|roll| <= 32768 so the product fits in int64 only. */
        int32_t den = iabs(yaw_r) + iabs(roll_r);
        turn_r = den ? (int32_t)(((int64_t)(yaw_r + roll_r) * lim) / den) : 0;
    }
    g->yaw_mdps = yaw_r * MDPS_PER_LSB;
    g->pitch_mdps = pitch_u * MDPS_PER_LSB;
    g->roll_mdps = roll_r * MDPS_PER_LSB;

    /* activation */
    int held = btn_held(c, in);
    if (held && !g->prev_btn) g->toggled ^= 1u;
    g->prev_btn = (uint8_t)held;
    int on;
    switch (c->act) {
    case G7_GACT_ALWAYS: on = !held; break;
    case G7_GACT_ADS_LT: on = in->lt > ADS_LT_THRESH; break;
    case G7_GACT_HOLD:   on = held; break;
    case G7_GACT_TOGGLE: on = g->toggled; break;
    case G7_GACT_SHIFT:  on = layer != 0u; break;
    default:             on = 0; break;
    }
    if (req & G7_GREQ_ENABLE) on = 1;
    if (req & G7_GREQ_CLUTCH) on = 0;
    if (c->mode == G7_GYRO_OFF || c->mode >= G7_GYRO_MODES || g->zero_left_us) on = 0;
    if (on && !g->active) {
        g->rem_x = g->rem_y = 0;
        for (unsigned i = 0; i < G7_GYRO_SMOOTH_SLOTS; i++) {
            g->sm_x[i] = g->sm_y[i] = 0;
            g->sm_dt[i] = 10000u;
        }
        g->ref_valid = 0;
        g->dpad_bits = 0;
    }
    g->active = (uint8_t)on;
    if ((req & G7_GREQ_RECENTER) != 0u) g->ref_valid = 0;
    if (!on) return;

    int32_t xr = c->space == G7_GSPACE_LOCAL_YAW ? yaw_r
               : c->space == G7_GSPACE_LOCAL_ROLL ? roll_r
               : c->space == G7_GSPACE_PLAYER ? player_r : turn_r;
    int32_t yr = pitch_u;
    if (c->flags & G7_GYRO_INV_X) xr = -xr;
    if (c->flags & G7_GYRO_INV_Y) yr = -yr;
    /* 0.1 deg/s units (|.| <= 33000) */
    int32_t xd = (xr * MDPS_PER_LSB) / 100, yd = (yr * MDPS_PER_LSB) / 100;
    int32_t speed = (int32_t)g7_gyro_isqrt((uint32_t)(xd * xd) + (uint32_t)(yd * yd));

    if (c->mode == G7_GYRO_MOUSE) {
        /* Soft tiered smoothing (GyroWiki): below p6/2 the 40 ms average,
         * above p6 the raw rate, blended between - smooths hand tremor at
         * aiming speed without adding lag to flicks. */
        g->sm_x[g->sm_i] = xr;
        g->sm_y[g->sm_i] = yr;
        g->sm_dt[g->sm_i] = (uint16_t)dt_us;
        g->sm_i = (uint8_t)((g->sm_i + 1u) % G7_GYRO_SMOOTH_SLOTS);
        if (c->p6) {
            int32_t hi = c->p6, lo = c->p6 / 2;
            int32_t wd = speed >= hi ? 4096 : speed <= lo ? 0 : ((speed - lo) * 4096) / (hi - lo);
            /* time-weighted mean of the newest 40 ms (at 10 ms ticks: the
             * plain mean of the last 4, as before) */
            int64_t sx = 0, sy = 0;
            uint32_t left = (uint32_t)G7_GYRO_SMOOTH_N * 10000u, used = 0;
            unsigned idx = g->sm_i;
            for (unsigned k = 0; k < G7_GYRO_SMOOTH_SLOTS && left; k++) {
                idx = (idx + G7_GYRO_SMOOTH_SLOTS - 1u) % G7_GYRO_SMOOTH_SLOTS;
                uint32_t w = g->sm_dt[idx] < left ? g->sm_dt[idx] : left;
                sx += (int64_t)g->sm_x[idx] * w;
                sy += (int64_t)g->sm_y[idx] * w;
                used += w;
                left -= w;
            }
            int32_t ax = used ? (int32_t)(sx / (int64_t)used) : 0;
            int32_t ay = used ? (int32_t)(sy / (int64_t)used) : 0;
            xr = (xr * wd + ax * (4096 - wd)) / 4096;
            yr = (yr * wd + ay * (4096 - wd)) / 4096;
        }
        /* gain Q12: tightening below p3 (scales with speed, no constant loss
         * at aiming speeds), then a gentle linear boost 1 -> 1 + p2 % reached
         * at p5 deg/s. */
        int32_t gq = 4096;
        if (c->p3 && speed < c->p3) gq = (speed * 4096) / c->p3;
        int32_t full = (c->p5 ? c->p5 : BOOST_FULL_DEF) * 10;
        int32_t t = speed >= full ? 4096 : (speed * 4096) / full;
        gq = (gq * (4096 + ((int32_t)c->p2 * t) / 100)) >> 12;     /* <= 4096 * 8540 */
        int32_t ratio = c->p4;                      /* percent */
        /* counts = deg * p1/10 * 4; deg*1e6 = mdps * ms */
        int64_t ux = (int64_t)xr * MDPS_PER_LSB * (int64_t)dt_us / 1000;
        int64_t uy = (int64_t)yr * MDPS_PER_LSB * (int64_t)dt_us / 1000;
        int64_t k = (int64_t)c->p1 * 27487;         /* * 0.4/1e6 * 65536 = >> 20 */
        int64_t cx = ((ux * k) >> 20) * gq >> 12;
        int64_t cy = (((((uy * k) >> 20) * gq >> 12) * ratio) * 655) >> 16;
        if (req & G7_GREQ_SNIPER) { cx = cx * 102 >> 8; cy = cy * 102 >> 8; }   /* 0.4x */
        cx += g->rem_x;
        cy += g->rem_y;
        int32_t ix = (int32_t)(cx >> 16), iy = (int32_t)(cy >> 16);  /* floor */
        g->rem_x = (int32_t)(cx - ((int64_t)ix * 65536));
        g->rem_y = (int32_t)(cy - ((int64_t)iy * 65536));
        out->mouse_dx = (int16_t)clampi(out->mouse_dx + ix, -32767, 32767);
        out->mouse_dy = (int16_t)clampi(out->mouse_dy - iy, -32767, 32767);  /* up = -dy */
        return;
    }

    if (c->mode == G7_GYRO_RSTICK || c->mode == G7_GYRO_LSTICK) {
        if (speed <= STICK_GATE_D10) return;
        int32_t vmax = (50 + 3 * (int32_t)c->p3) * 10;
        int32_t v = clampi((speed * 4096) / vmax, 0, 4096);
        uint32_t e8 = (uint32_t)c->p4 * 256u / 50u;
        if (e8 < 128u) e8 = 128u;
        v = g7_gyro_curve(v, e8);
        v = clampi((v * (int32_t)c->p1 * 4) / 100, 0, 4096);
        int32_t adz = ((int32_t)c->p2 * 35 * 4096) / 10000;
        if (v > 0) v = adz + ((v * (4096 - adz)) >> 12);
        int32_t dx = (xd * 4096) / speed, dy = (yd * 4096) / speed;   /* Q12 dir */
        int32_t sx = (((v * dx) >> 12) * 2047) >> 12;
        int32_t sy = (((v * dy) >> 12) * 2047) >> 12;
        if (c->mode == G7_GYRO_RSTICK) add_stick(&out->rx, &out->ry, sx, sy);
        else add_stick(&out->lx, &out->ly, sx, sy);
        return;
    }

    if (c->mode == G7_GYRO_DPAD) {
        if (!g->ref_valid) {
            g->ref[0] = u[0]; g->ref[1] = u[1]; g->ref[2] = u[2];
            g->ref_valid = 1;
        }
        /* signed angle (as sin, Q12) between reference and current up vector,
         * pitch in the x-z plane (nose up +), roll in the x-y plane (right +) */
        int32_t tp = tilt_sin(g->ref[0], g->ref[2], u[0], u[2]);
        int32_t tr = -tilt_sin(g->ref[0], g->ref[1], u[0], u[1]);
        if (c->flags & G7_GYRO_INV_Y) tp = -tp;
        if (c->flags & G7_GYRO_INV_X) tr = -tr;
        int32_t hyst = (int32_t)c->p3 * 2;                  /* p3/5 deg, in 0.1 deg */
        int32_t ep = (int32_t)c->p1 * 6, er = (int32_t)c->p2 * 4;   /* 0.1 deg */
        if (ep < 50) ep = 50;
        if (er < 50) er = 50;
        int32_t on_p = sin_q12(ep), off_p = sin_q12(ep - hyst);
        int32_t on_r = sin_q12(er), off_r = sin_q12(er - hyst);
        uint8_t b = g->dpad_bits, nb = 0;
        uint8_t U = 1u, D = 2u, L = 4u, R = 8u;
        if (tp >= ((b & U) ? off_p : on_p)) nb |= U;
        if (-tp >= ((b & D) ? off_p : on_p)) nb |= D;
        if (tr >= ((b & R) ? off_r : on_r)) nb |= R;
        if (-tr >= ((b & L) ? off_r : on_r)) nb |= L;
        if (c->p4 <= 65u && (nb & (U | D)) && (nb & (L | R))) {
            /* 4-way: keep the axis that is further past its threshold */
            if ((int64_t)iabs(tp) * on_r >= (int64_t)iabs(tr) * on_p) nb &= (uint8_t)(U | D);
            else nb &= (uint8_t)(L | R);
        }
        g->dpad_bits = nb;
        if (nb & U) out->gamepad_buttons |= G7_BIT(G7_BTN_DPAD_UP);
        if (nb & D) out->gamepad_buttons |= G7_BIT(G7_BTN_DPAD_DOWN);
        if (nb & L) out->gamepad_buttons |= G7_BIT(G7_BTN_DPAD_LEFT);
        if (nb & R) out->gamepad_buttons |= G7_BIT(G7_BTN_DPAD_RIGHT);
    }
}
