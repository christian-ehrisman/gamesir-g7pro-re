#include "g7_trigger.h"

static void zero_bytes(void *p, unsigned n)
{
    uint8_t *b = (uint8_t *)p;
    for (unsigned i = 0; i < n; i++) {
        b[i] = 0;
    }
}

void g7_trigger_filter_init(g7_trigger_filter_t *st)
{
    zero_bytes(st, sizeof(*st));
}

void g7_trigger_init(g7_trigger_t *t)
{
    g7_trigger_filter_init(&t->filter);
    t->endstop = 1; /* stock scan prologue 0x1e08d18/d22 */
}

uint16_t g7_trigger_transform(uint16_t raw)
{
    uint32_t r0 = ((uint32_t)raw << 2) ^ 0xFFCu;
    return (uint16_t)(r0 & 0xFFFFu);
}

uint16_t g7_trigger_filter_step(g7_trigger_filter_t *st, uint16_t val)
{
    /* Shift the 8-halfword history down: hist[6] -> hist[7] ... hist[0] ->
     * hist[1], then insert new sample at hist[0] (state+46..60). */
    for (unsigned i = 7; i > 0; i--) {
        st->hist[i] = st->hist[i - 1];
    }
    st->hist[0] = val;

    if (!st->ready) {
        /* Warm-up counter b[state+43]; returns 0 until 8 samples seen. */
        st->count++;
        if (st->count >= 8) {
            st->count = 0;
            st->ready = 1;
        }
        return 0;
    }

    uint32_t sum = 0;
    for (unsigned i = 0; i < 8; i++) {
        sum += st->hist[i];
    }
    uint16_t avg = (uint16_t)(sum >> 3);

    /* Stock updates stored filtered value h[state+44] only when the new
     * average differs by more than 3 (0x1e198a2 abs-diff call). */
    uint16_t diff = (avg >= st->value) ? (uint16_t)(avg - st->value)
                                       : (uint16_t)(st->value - avg);
    if (diff > 3) {
        st->value = avg;
    }
    return avg;
}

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

uint16_t g7_trigger_process(g7_trigger_t *t, uint16_t raw_adc,
                            const uint8_t cfg[G7_TRIGGER_CFG_LEN])
{
    uint16_t xformed = g7_trigger_transform(raw_adc);
    uint16_t filtered = g7_trigger_filter_step(&t->filter, xformed);
    if (filtered >= 13u) {
        t->endstop = 0;
    }
    return g7_trigger_curve(cfg, filtered);
}
