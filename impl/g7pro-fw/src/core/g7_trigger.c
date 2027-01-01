#include "g7_trigger.h"
#include "g7_lkrec.h"   /* g7_lkrec_crc16 */

/* ---- calibration ---------------------------------------------------------- */

void g7_trigger_init(g7_trigger_t *t)
{
    uint8_t *b = (uint8_t *)t;
    for (unsigned i = 0; i < sizeof(*t); i++) {
        b[i] = 0;
    }
    t->cal_src = G7_TRIG_CAL_AUTO;
}

static int cal_ok(uint16_t rest, uint16_t full)
{
    return rest <= 4092u && rest > full &&
           (uint16_t)(rest - full) >= G7_TRIG_MIN_SPAN;
}

int g7_trigger_set_cal(g7_trigger_t *t, uint16_t rest, uint16_t full,
                       uint8_t src)
{
    if (!cal_ok(rest, full)) {
        return -1;
    }
    t->cal_rest = rest;
    t->cal_full = full;
    t->cal_src = src;
    if (t->ready) {
        /* Live re-calibration: keep the tracked rest, take the new full. */
        t->full = full;
    }
    return 0;
}

int g7_trigger_parse_stock_cal(const uint8_t rec[6], uint16_t *rest,
                               uint16_t *full)
{
    /* Stock load 0x1e0ce56..0x1e0ce72: big-endian h[T+4] = rest,
     * h[T+6] = full, sentinel a6 6a at bytes 4..5 (save 0x1e0054c). */
    if (rec[4] != 0xA6u || rec[5] != 0x6Au) {
        return -1;
    }
    uint16_t r = (uint16_t)((rec[0] << 8) | rec[1]);
    uint16_t f = (uint16_t)((rec[2] << 8) | rec[3]);
    if (!cal_ok(r, f)) {
        return -1;
    }
    *rest = r;
    *full = f;
    return 0;
}

uint16_t g7_trigger_transform(uint16_t raw)
{
    uint32_t r0 = ((uint32_t)raw << 2) ^ 0xFFCu;
    return (uint16_t)(r0 & 0xFFFFu);
}

/* ---- linearisation ------------------------------------------------------- */

uint16_t g7_trigger_linearize(uint16_t rest, uint16_t full, uint16_t v)
{
    if (v >= rest) {
        return 0;
    }
    if (rest <= full) {
        return G7_TRIGGER_MAX;
    }
    uint32_t span = (uint32_t)rest - full;
    if (span <= G7_TRIG_FULL_MARGIN + G7_TRIG_REST_MARGIN + 25u) {
        /* Too short for the stock segments: plain linear. */
        uint32_t q = ((uint32_t)(rest - v) * G7_TRIGGER_MAX) / span;
        return (uint16_t)(q > G7_TRIGGER_MAX ? G7_TRIGGER_MAX : q);
    }
    uint32_t d = span - G7_TRIG_FULL_MARGIN - G7_TRIG_REST_MARGIN;
    uint32_t bp[6];
    bp[0] = rest;
    for (uint32_t k = 1; k <= 4u; k++) {
        bp[k] = rest - (d * k * k) / 25u;   /* 0.04, 0.16, 0.36, 0.64 */
    }
    bp[5] = (uint32_t)full + G7_TRIG_FULL_MARGIN;
    if (v <= bp[5]) {
        return G7_TRIGGER_MAX;
    }
    for (uint32_t k = 0; k < 5u; k++) {
        if (v > bp[k + 1] || k == 4u) {
            uint32_t len = bp[k] - bp[k + 1];
            uint32_t num = k * G7_TRIGGER_MAX * len +
                           (bp[k] - v) * G7_TRIGGER_MAX;
            uint32_t q = num / (5u * len);
            return (uint16_t)(q > G7_TRIGGER_MAX ? G7_TRIGGER_MAX : q);
        }
    }
    return G7_TRIGGER_MAX;
}

/* ---- per-tick filter + drift --------------------------------------------- */

static void start_live(g7_trigger_t *t, uint16_t v)
{
    t->value = v;
    t->rest = v;   /* assume released at power-on, as stock (h[T+4] = v-16) */
    if (t->cal_src != G7_TRIG_CAL_AUTO) {
        /* Pressed while booting: fall back to the stored rest; the
         * released-further tracker corrects it once let go. */
        if ((uint32_t)v + 400u < t->cal_rest) {
            t->rest = t->cal_rest;
        }
        t->full = t->cal_full;
    } else {
        t->full = v > G7_TRIG_DEFAULT_SPAN ? (uint16_t)(v - G7_TRIG_DEFAULT_SPAN)
                                           : 0u;
    }
}

uint16_t g7_trigger_feed(g7_trigger_t *t, uint16_t v)
{
    return g7_trigger_feed_ms(t, v, t->last_valid ? t->last_ms + 10u : 0u);
}

uint16_t g7_trigger_feed_ms(g7_trigger_t *t, uint16_t v, uint32_t now_ms)
{
    uint32_t prev_ms = t->last_valid ? t->last_ms : now_ms - 10u;
    t->last_ms = now_ms;
    t->last_valid = 1u;
    if (!t->ready) {
        /* Stock warm-up b[T+43]: the first 8 samples report 0. */
        if (++t->warm >= 8u) {
            t->ready = 1;
            start_live(t, v);
        }
        t->lin = 0;
        return 0;
    }
    /* Stock h[T+44]: only move when the new mean differs by more than 3. */
    uint16_t diff = v >= t->value ? (uint16_t)(v - t->value)
                                  : (uint16_t)(t->value - v);
    if (diff > 3u) {
        t->value = v;
    }
    v = t->value;

    /* Released further than the tracked rest (stopper removed, drift up):
     * follow after a short persistence (stock uncalibrated path rebases
     * after 51 samples; we do it for every calibration source). */
    if (v > t->rest) {
        /* above rest for G7_TRIG_UP_MS, counted from the last sample that was
         * not (at 10 ms samples: the 10th in a row, as before) */
        if (!t->up_on) {
            t->up_on = 1u;
            t->up_t0 = prev_ms;
        }
        if (now_ms - t->up_t0 >= G7_TRIG_UP_MS) {
            t->rest = v;
            t->up_on = 0u;
        }
    } else {
        t->up_on = 0u;
    }
    /* Uncalibrated: extend the range to the deepest press seen (stock
     * 0x1e16b5c: h[T+6] = v while b[T+0] == 0). */
    if (t->cal_src == G7_TRIG_CAL_AUTO && v < t->full) {
        t->full = v;
    }

    uint16_t rest = t->rest > G7_TRIG_LIVE_MARGIN
                        ? (uint16_t)(t->rest - G7_TRIG_LIVE_MARGIN) : 0u;
    t->lin = g7_trigger_linearize(rest, t->full, v);
    return t->lin;
}

static uint16_t below_rest(const g7_trigger_t *t)
{
    return t->value < t->rest ? (uint16_t)(t->rest - t->value) : 0u;
}

static int moved(uint16_t a, uint16_t b, uint16_t band)
{
    return (a > b ? a - b : b - a) > band;
}

static void solo_rezero(g7_trigger_t *t, uint32_t now_ms)
{
    uint16_t d = below_rest(t);
    int calibrated = t->cal_src != G7_TRIG_CAL_AUTO;
    if (d <= G7_TRIG_LIVE_MARGIN || d > G7_TRIG_SOLO_BAND ||
        (calibrated && (uint32_t)t->value + G7_TRIG_SOLO_BAND < t->cal_rest)) {
        t->solo_t0 = 0;
        return;
    }
    if (t->solo_t0 == 0 || moved(t->value, t->solo_ref, G7_TRIG_CM_STILL)) {
        t->solo_ref = t->value;
        t->solo_t0 = now_ms | 1u;
        return;
    }
    if ((uint32_t)(now_ms - t->solo_t0) >= G7_TRIG_SOLO_MS) {
        t->rest = t->value;
        t->rezeros++;
        t->solo_t0 = 0;
    }
}

static void common_mode(g7_trigger_t *a, g7_trigger_t *b, uint32_t now_ms);

void g7_trigger_common_mode(g7_trigger_t *a, g7_trigger_t *b, uint32_t now_ms)
{
    if (!a->ready || !b->ready) {
        return;
    }
    common_mode(a, b, now_ms);
    solo_rezero(a, now_ms);
    solo_rezero(b, now_ms);
}

static void common_mode(g7_trigger_t *a, g7_trigger_t *b, uint32_t now_ms)
{
    uint16_t da = below_rest(a), db = below_rest(b);
    int same = da >= 4u && db >= 4u &&
               da <= G7_TRIG_CM_BAND && db <= G7_TRIG_CM_BAND &&
               !moved(da, db, G7_TRIG_CM_MATCH);
    if (!same) {
        a->cm_t0 = 0;
        return;
    }
    if (a->cm_t0 == 0 || moved(a->value, a->cm_ref, G7_TRIG_CM_STILL) ||
        moved(b->value, b->cm_ref, G7_TRIG_CM_STILL)) {
        a->cm_ref = a->value;
        b->cm_ref = b->value;
        a->cm_t0 = now_ms | 1u;
        return;
    }
    if ((uint32_t)(now_ms - a->cm_t0) >= G7_TRIG_CM_MS) {
        /* Both triggers sank by the same amount and sat still: that is a
         * supply/temperature offset, not two identical light presses. */
        a->rest = a->value;
        b->rest = b->value;
        a->rezeros++;
        b->rezeros++;
        a->cm_t0 = 0;
    }
}

/* ---- stock curve 0x1e16b6e ----------------------------------------------- */

static uint16_t scale_byte_pct(uint8_t pct)
{
    return (uint16_t)(((uint32_t)pct * 1023u) / 100u);
}

static uint16_t piecewise_curve(const uint8_t *cfg, uint16_t v)
{
    uint16_t x[5], y[5];
    for (unsigned i = 0; i < 5; i++) {
        uint8_t nx = cfg[G7_TRIGGER_CFG_NODES + 2u * i];
        uint8_t ny = cfg[G7_TRIGGER_CFG_NODES + 2u * i + 1u];
        x[i] = (uint16_t)(((uint32_t)nx * 1023u) / 255u);
        y[i] = (uint16_t)(((uint32_t)ny * 1023u) / 255u);
    }

    if (v == 0) {
        return 0;
    }

    if (v < y[0]) {
        if (x[0] != 0) {
            return (uint16_t)(((uint32_t)v * y[0]) / x[0]);
        }
        return v;
    }

    static const uint8_t x_hi[4] = {1, 2, 3, 4};
    for (unsigned seg = 0; seg < 4; seg++) {
        uint16_t x0 = (seg == 0) ? y[0] : x[seg];
        uint16_t x1 = x[x_hi[seg]];
        uint16_t y0 = y[seg];
        uint16_t y1 = y[seg + 1];
        if (v < x1) {
            if (x1 <= x0 || y1 <= y0) {
                return v; /* stock 0x1e16d10 / 0x1e16d12 fallback r4=r3 */
            }
            int32_t num = (int32_t)(v - x0) * (int32_t)(y1 - y0);
            int32_t q = num / (int32_t)(x1 - x0); /* signed division */
            return (uint16_t)(q + (int32_t)y0);
        }
    }

    /* Beyond the last node: stock 0x1e16cd4..0x1e16d0e. */
    if (cfg[G7_TRIGGER_CFG_NODES + 9u] == 255u) {
        return 1023u; /* y4 = 255 -> Y4 = 1023 */
    }
    if (cfg[G7_TRIGGER_CFG_NODES + 8u] == 255u) {
        return y[4]; /* x4 = 255 -> Y4 */
    }
    int32_t dx = 1023 - (int32_t)x[4];
    int32_t dy = 1023 - (int32_t)y[4];
    int32_t num = ((int32_t)v - (int32_t)x[4]) * dy;
    int32_t q = num / dx;
    return (uint16_t)(q + (int32_t)y[4]);
}

uint16_t g7_trigger_curve(const uint8_t cfg[G7_TRIGGER_CFG_LEN], uint16_t val)
{
    uint32_t r3 = val; /* value after start/end scaling */

    if (cfg[G7_TRIGGER_CFG_ENABLE] == 1) {
        uint16_t start = scale_byte_pct(cfg[G7_TRIGGER_CFG_START_PCT]);
        uint16_t end = scale_byte_pct(cfg[G7_TRIGGER_CFG_END_PCT]);
        if (end > start) {
            if (val <= start) {
                r3 = 0;
            } else {
                uint32_t num = ((uint32_t)val - start) * 1023u;
                int32_t q = (int32_t)num / (int32_t)(end - start); /* (s) */
                /* Stock accepts q when (q & 0xfc00) <= 1023; clean-room
                 * clamps the rare out-of-range case to 0..1023. */
                if (q < 0) {
                    q = 0;
                } else if (q > 1023) {
                    q = 1023;
                }
                r3 = (uint32_t)q;
            }
        } else if (end == start) {
            r3 = (val != 0) ? 1023u : 0u;
        } else {
            r3 = val; /* end < start: unchanged */
        }
    }

    uint32_t r4;
    if ((int8_t)cfg[G7_TRIGGER_CFG_CURVE_MODE] >= 0 &&
        cfg[G7_TRIGGER_CFG_CURVE_EN] == 1) {
        r4 = (r3 == 0) ? 0u : piecewise_curve(cfg, (uint16_t)r3);
    } else {
        r4 = r3;
    }

    if (cfg[G7_TRIGGER_CFG_ENABLE] == 1) {
        uint32_t lo = cfg[G7_TRIGGER_CFG_REMAP_LO];
        uint32_t hi = cfg[G7_TRIGGER_CFG_REMAP_HI];
        if (hi > lo) {
            if (r4 == 0) {
                r4 = 0;
            } else {
                uint32_t lo_s = lo * 1023u / 100u;
                uint32_t hi_s = hi * 1023u / 100u;
                uint32_t out = lo_s + ((hi_s - lo_s) * r4) / 1023u;
                r4 = (out <= hi_s) ? out : hi_s;
            }
        } else if (hi == lo) {
            if (r4 != 0) {
                r4 = hi * 1023u / 100u;
            }
        }
        /* hi < lo: stock 0x1e16d4c leaves the curve value unchanged. */
    }

    return (uint16_t)r4;
}

/* ---- hair trigger 0x1e11c3c ---------------------------------------------- */

void g7_trigger_hair_thresholds(const uint8_t cfg[G7_TRIGGER_CFG_LEN],
                                uint16_t *press, uint16_t *release)
{
    uint8_t p = cfg[G7_TRIGGER_CFG_HAIR_PRESS];
    uint8_t r = cfg[G7_TRIGGER_CFG_HAIR_RELEASE];
    *press = p ? (uint16_t)(((uint32_t)p * 1023u) / 100u) : 10u;
    *release = (r == 100u) ? 1012u : (uint16_t)(((uint32_t)r * 1023u) / 100u);
}

uint16_t g7_trigger_hair(g7_trigger_hair_t *h, uint8_t mode, uint16_t press,
                         uint16_t release, uint16_t v)
{
    if (v >= G7_TRIGGER_MAX) {
        h->state = 1;
        h->armed = 1;
        h->extreme = G7_TRIGGER_MAX;
        return G7_TRIGGER_MAX;
    }
    if (v == 0) {
        h->state = 0;
        h->armed = 0;
        h->extreme = 0;
        return 0;
    }
    if (mode == 1u) {
        /* Dynamic: re-arm from wherever the finger stops. */
        if (!h->state) {
            if (v < h->extreme) {
                h->extreme = v;
                return 0;
            }
            if ((uint16_t)(v - h->extreme) >= press) {
                h->state = 1;
                h->extreme = v;
                return G7_TRIGGER_MAX;
            }
            return 0;
        }
        if (v > h->extreme) {
            h->extreme = v;
            return G7_TRIGGER_MAX;
        }
        if ((uint16_t)(h->extreme - v) >= (uint16_t)(G7_TRIGGER_MAX - release)) {
            h->state = 0;
            h->extreme = v;
            return 0;
        }
        return G7_TRIGGER_MAX;
    }
    if (mode == 2u) {
        /* Static: press at >= release point, let go at <= press point. */
        if (!h->state) {
            if (v < release) {
                h->armed = 1;
                return 0;
            }
            if (h->armed) {
                h->state = 1;
                h->armed = 0;
                return G7_TRIGGER_MAX;
            }
            return 0;
        }
        if (v > press) {
            h->armed = 1;
            return G7_TRIGGER_MAX;
        }
        h->state = 0;
        h->armed = 0;
        return 0;
    }
    h->state = 0;
    h->extreme = 0;
    return 0;
}

uint16_t g7_trigger_output(g7_trigger_t *t,
                           const uint8_t cfg[G7_TRIGGER_CFG_LEN], int endstop)
{
    if (endstop) {
        /* Trigger-stop micro-switch (key1 bit29/30): stock 0x1e57d3a forces
         * 1023 and sets b[S+0x5f8/0x5fc], which also bypasses hair trigger. */
        t->hair.state = 1;
        t->hair.extreme = G7_TRIGGER_MAX;
        t->out = G7_TRIGGER_MAX;
        return t->out;
    }
    uint16_t v = g7_trigger_curve(cfg, t->lin);
    uint8_t hb = cfg[G7_TRIGGER_CFG_HAIR];
    if (hb & 0x80u) {
        uint16_t p, r;
        g7_trigger_hair_thresholds(cfg, &p, &r);
        v = g7_trigger_hair(&t->hair, (uint8_t)(hb & 0x7Fu), p, r, v);
    }
    t->out = v;
    return v;
}

/* ---- our EEPROM record ---------------------------------------------------- */

void g7_trigrec_encode(const g7_trigrec_t *r, uint8_t out[G7_TRIGREC_SIZE])
{
    for (unsigned i = 0; i < G7_TRIGREC_SIZE; i++) {
        out[i] = 0;
    }
    out[0] = 'G';
    out[1] = 'T';
    out[2] = G7_TRIGREC_VERSION;
    out[3] = r->flags;
    for (unsigned k = 0; k < 2; k++) {
        out[4 + 4 * k] = (uint8_t)(r->rest[k] & 0xFFu);
        out[5 + 4 * k] = (uint8_t)(r->rest[k] >> 8);
        out[6 + 4 * k] = (uint8_t)(r->full[k] & 0xFFu);
        out[7 + 4 * k] = (uint8_t)(r->full[k] >> 8);
    }
    uint16_t c = g7_lkrec_crc16(out, 30);
    out[30] = (uint8_t)(c & 0xFFu);
    out[31] = (uint8_t)(c >> 8);
}

int g7_trigrec_decode(const uint8_t in[G7_TRIGREC_SIZE], g7_trigrec_t *r)
{
    int erased = 1;
    for (unsigned i = 0; i < G7_TRIGREC_SIZE; i++) {
        if (in[i] != 0xFFu) {
            erased = 0;
            break;
        }
    }
    if (erased) {
        return 0;
    }
    uint16_t c = (uint16_t)(in[30] | (in[31] << 8));
    if (in[0] != 'G' || in[1] != 'T' || in[2] != G7_TRIGREC_VERSION ||
        c != g7_lkrec_crc16(in, 30)) {
        return -1;
    }
    r->flags = in[3];
    for (unsigned k = 0; k < 2; k++) {
        r->rest[k] = (uint16_t)(in[4 + 4 * k] | (in[5 + 4 * k] << 8));
        r->full[k] = (uint16_t)(in[6 + 4 * k] | (in[7 + 4 * k] << 8));
    }
    return 1;
}
