#include "g7_rumble.h"

/* No libc on the target core build: small local helpers. */
static void zero8(uint8_t *d, unsigned n)
{
    while (n--) {
        *d++ = 0u;
    }
}

void g7_rumble_init(g7_rumble_t *r)
{
    zero8((uint8_t *)r, (unsigned)sizeof(*r));
}

void g7_rumble_stop(g7_rumble_t *r)
{
    zero8(r->amp, G7_RUM_N);
    r->active = 0;
    r->timed = 0;
    r->on_phase = 0;
    r->repeats_left = 0;
}

static uint8_t scale100(uint8_t v)
{
    if (v >= 100u) {
        return 255u;
    }
    return (uint8_t)(((unsigned)v * 255u + 50u) / 100u);
}

int g7_rumble_parse(g7_rumble_t *r, const uint8_t *d, size_t n, uint32_t now_ms)
{
    if (d == NULL || n < 5u) {
        r->ignored++;
        return 0;
    }
    uint8_t en = d[0];
    uint8_t lt = d[1], rt = d[2], left = d[3], right = d[4];
    int xbox = (n >= 8u);
    if (xbox) {
        lt = scale100(lt);
        rt = scale100(rt);
        left = scale100(left);
        right = scale100(right);
    }
    g7_rumble_stop(r);
    r->amp[G7_RUM_RIGHT] = (en & 0x01u) ? right : 0u;
    r->amp[G7_RUM_LEFT] = (en & 0x02u) ? left : 0u;
    r->amp[G7_RUM_RT] = (en & 0x04u) ? rt : 0u;
    r->amp[G7_RUM_LT] = (en & 0x08u) ? lt : 0u;
    r->accepted++;

    int any = 0;
    for (unsigned i = 0; i < G7_RUM_N; i++) {
        any |= (r->amp[i] != 0u);
    }
    if (!any) {
        return 1;                      /* explicit stop */
    }
    if (xbox) {
        if (d[5] == 0u) {              /* zero on-time: nothing to play */
            g7_rumble_stop(r);
            return 1;
        }
        r->timed = 1;
        r->on_ms = (uint16_t)(d[5] * 10u);
        r->off_ms = (uint16_t)(d[6] * 10u);
        r->repeats_left = d[7];
    }
    r->active = 1;
    r->on_phase = 1;
    r->t0 = now_ms;
    return 1;
}

int g7_rumble_out(g7_rumble_t *r, uint32_t now_ms, uint8_t amp[G7_RUM_N])
{
    zero8(amp, G7_RUM_N);
    if (!r->active) {
        return 0;
    }
    uint32_t el = now_ms - r->t0;
    if (!r->timed) {
        if (el >= G7_RUM_RAW_TIMEOUT_MS) {
            g7_rumble_stop(r);
            return 0;
        }
    } else if (r->off_ms == 0u) {
        /* Continuous: (repeats + 1) back-to-back on periods. */
        uint32_t cycles = el / r->on_ms;
        if (cycles > r->repeats_left) {
            g7_rumble_stop(r);
            return 0;
        }
        r->repeats_left = (uint8_t)(r->repeats_left - cycles);
        r->t0 += cycles * r->on_ms;
    } else {
        /* At most a few phase changes per call; a long stall just ends the
         * pattern early rather than replaying missed cycles. */
        for (unsigned guard = 0; guard < 4u; guard++) {
            if (r->on_phase) {
                if (el < r->on_ms) {
                    break;
                }
                r->t0 += r->on_ms;
                r->on_phase = 0;
            } else {
                if (el < r->off_ms) {
                    break;
                }
                r->t0 += r->off_ms;
                if (r->repeats_left == 0u) {
                    g7_rumble_stop(r);
                    return 0;
                }
                r->repeats_left--;
                r->on_phase = 1;
            }
            el = now_ms - r->t0;
        }
        if (!r->on_phase) {
            return 0;
        }
        if (el >= (uint32_t)r->on_ms + r->off_ms) {
            /* Fell far behind (stall): stop instead of catching up. */
            g7_rumble_stop(r);
            return 0;
        }
    }
    for (unsigned i = 0; i < G7_RUM_N; i++) {
        amp[i] = r->amp[i];
    }
    return 1;
}

uint16_t g7_rumble_duty(uint8_t amp)
{
    if (amp == 0u) {
        return 0u;
    }
    return (uint16_t)(G7_RUM_DUTY_LO +
                      ((G7_RUM_DUTY_HI - G7_RUM_DUTY_LO) * (unsigned)amp + 127u) / 255u);
}
