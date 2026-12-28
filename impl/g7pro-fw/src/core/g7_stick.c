/* hjc723 stick stream parser: see include/g7_stick.h. */
#include "g7_stick.h"
#include "g7_lkrec.h"

static const uint8_t hjc_ids[G7_HJC_AXES] = { 0xAA, 0x55, 0xCC, 0x33 };

void g7_hjc_init(g7_hjc_t *h)
{
    uint8_t *p = (uint8_t *)h;
    for (unsigned i = 0; i < sizeof(*h); i++) {
        p[i] = 0;
    }
    g7_hjc_reset_minmax(h);
}

void g7_hjc_reset_minmax(g7_hjc_t *h)
{
    for (int i = 0; i < G7_HJC_AXES; i++) {
        h->min[i] = 0xFFFF;
        h->max[i] = 0;
    }
}

uint8_t g7_hjc_crc8(const uint8_t *p, int n)
{
    uint8_t c = 0;
    while (n--) {
        c ^= *p++;
        for (int k = 0; k < 8; k++) {
            c = (c & 0x80u) ? (uint8_t)((c << 1) ^ 0x31u) : (uint8_t)(c << 1);
        }
    }
    return c;
}

static int absdiff(int a, int b)
{
    return a > b ? a - b : b - a;
}

static void accept(g7_hjc_t *h, int i, uint16_t v)
{
    h->raw[i] = v;
    h->seen |= (uint8_t)(1u << i);
    h->cand_ok &= (uint8_t)~(1u << i);
    h->sum[i] += v;
    if (h->cnt[i] < 0xFFFFu) {
        h->cnt[i]++;
    } else {
        h->sum[i] = v;      /* never read for ~20 s: restart the mean */
        h->cnt[i] = 1;
    }
    if (v < h->min[i]) {
        h->min[i] = v;
    }
    if (v > h->max[i]) {
        h->max[i] = v;
    }
}

static void value(g7_hjc_t *h, int i, uint16_t v)
{
    uint8_t bit = (uint8_t)(1u << i);
    if (!(h->seen & bit) || absdiff(v, h->raw[i]) <= G7_HJC_JUMP ||
        ((h->cand_ok & bit) && absdiff(v, h->cand[i]) <= G7_HJC_AGREE)) {
        accept(h, i, v);
        return;
    }
    if (h->cand_ok & bit) {
        h->glitches++;      /* the previous candidate never got confirmed */
    }
    h->cand[i] = v;
    h->cand_ok |= bit;
}

void g7_hjc_byte(g7_hjc_t *h, uint8_t b)
{
    h->bytes++;
    h->w[0] = h->w[1];
    h->w[1] = h->w[2];
    h->w[2] = h->w[3];
    h->w[3] = b;
    if (++h->n < 4) {
        return;
    }
    int axis = -1;
    for (int i = 0; i < G7_HJC_AXES; i++) {
        if (h->w[0] == hjc_ids[i]) {
            axis = i;
        }
    }
    if (axis < 0 || g7_hjc_crc8(h->w, 3) != h->w[3]) {
        if (h->synced) {
            h->bad++;       /* where a frame was due */
            h->synced = 0;
        }
        h->n = 3;           /* slide by one byte */
        return;
    }
    h->n = 0;
    h->synced = 1;
    h->frames++;
    uint16_t v = (uint16_t)((h->w[1] << 8) | h->w[2]);
    if (v & 0x8000u) {
        h->hibit++;
        return;
    }
    value(h, axis, v);
}

int g7_hjc_take(g7_hjc_t *h, int axis, uint16_t *out)
{
    uint32_t sum = h->sum[axis];
    uint32_t cnt = h->cnt[axis];
    h->sum[axis] = 0;
    h->cnt[axis] = 0;
    if (!cnt) {
        return 0;
    }
    *out = (uint16_t)((sum + cnt / 2u) / cnt);
    return 1;
}

/* ---- Axis processing ---------------------------------------------------- */

void g7_stick_axis_init(g7_stick_axis_t *a)
{
    uint8_t *p = (uint8_t *)a;
    for (unsigned i = 0; i < sizeof(*a); i++) {
        p[i] = 0;
    }
    a->span_pos = a->span_neg = G7_STICK_SPAN0;
}

void g7_stick_axis_relearn(g7_stick_axis_t *a)
{
    if (a->cal) {
        a->centre = a->cal_centre;     /* calibrated: nothing to learn */
        a->centre_frac = 0;
        return;
    }
    a->phase = G7_STICK_NEW;
    a->rest_n = 0;
    a->rest_sum = 0;
}

void g7_stick_axis_hold(g7_stick_axis_t *a, uint32_t now)
{
    a->hold = 1;
    a->hold_t0 = now;
    a->pend_pos = a->pend_neg = 0;     /* read on the way into the click */
}

static void learn(g7_stick_axis_t *a, int32_t d, uint32_t now)
{
    if (a->hold) {
        if (now - a->hold_t0 < G7_STICK_HOLD_MS) {
            return;
        }
        a->hold = 0;
    }
    int pending = a->pend_pos || a->pend_neg;
    if (d > a->span_pos && d > a->pend_pos) {
        a->pend_pos = d;
    } else if (-d > a->span_neg && -d > a->pend_neg) {
        a->pend_neg = -d;
    }
    if (!a->pend_pos && !a->pend_neg) {
        return;
    }
    if (!pending) {
        a->pend_t0 = now;
    }
    if (now - a->pend_t0 < G7_STICK_COMMIT_MS) {
        return;
    }
    if (a->pend_pos > a->span_pos) {
        a->span_pos = a->pend_pos;
    }
    if (a->pend_neg > a->span_neg) {
        a->span_neg = a->pend_neg;
    }
    a->pend_pos = a->pend_neg = 0;
}

int32_t g7_stick_axis_read(g7_stick_axis_t *a, int32_t raw, uint32_t now)
{
    if (a->phase != G7_STICK_READY) {
        if (raw <= G7_STICK_LO || raw >= G7_STICK_HI) {
            return 0;                  /* implausible rest: skip */
        }
        if (a->phase == G7_STICK_NEW) {
            a->phase = G7_STICK_SETTLING;
            a->t0 = now;
        }
        if (a->phase == G7_STICK_SETTLING) {
            a->centre = raw;
            if (now - a->t0 >= G7_STICK_SETTLE_MS) {
                a->phase = G7_STICK_LEARNING;
                a->t0 = now;
                a->rest_n = 0;
                a->rest_sum = 0;
            }
            return 0;
        }
        int32_t dev = raw - a->centre;
        if (a->rest_n > 0 && (dev > G7_STICK_STILL || dev < -G7_STICK_STILL)) {
            if (++a->odd < 3) {
                return 0;
            }
            a->odd = 0;
            a->restarts++;
            a->t0 = now;
            a->rest_n = 0;
            a->rest_sum = 0;
            a->centre = raw;
            return 0;
        }
        a->odd = 0;
        a->rest_sum += (uint32_t)raw;
        a->rest_n++;
        a->centre = (int32_t)(a->rest_sum / a->rest_n);
        if (now - a->t0 >= G7_STICK_LEARN_MS) {
            a->phase = G7_STICK_READY;
        }
        return 0;
    }
    int32_t d = raw - a->centre;
    if (!a->hold_centre && d > -G7_STICK_RECENTRE && d < G7_STICK_RECENTRE) {
        a->centre_frac += d;
        a->centre += a->centre_frac / 1024;
        a->centre_frac %= 1024;
        d = raw - a->centre;
    }
    if (!a->cal) {
        learn(a, d, now);
    }
    int32_t v;
    if (d >= 0) {
        v = d * 32767 / (a->span_pos - G7_STICK_MARGIN);
    } else {
        v = d * 32767 / (a->span_neg - G7_STICK_MARGIN);
    }
    return v > 32767 ? 32767 : v < -32767 ? -32767 : v;
}

uint32_t g7_isqrt(uint32_t n)
{
    uint32_t r = 0, bit = 1u << 30;
    while (bit > n) {
        bit >>= 2;
    }
    while (bit) {
        if (n >= r + bit) {
            n -= r + bit;
            r = (r >> 1) + bit;
        } else {
            r >>= 1;
        }
        bit >>= 2;
    }
    return r;
}

void g7_stick_radial(int32_t x, int32_t y, int32_t inner, int32_t *ox, int32_t *oy)
{
    uint32_t r = g7_isqrt((uint32_t)(x * x) + (uint32_t)(y * y));
    if (r <= (uint32_t)inner) {
        *ox = *oy = 0;
        return;
    }
    uint32_t rr = (r - (uint32_t)inner) * 32767u / (uint32_t)(32767 - inner);
    if (rr > 32767u) {
        rr = 32767u;
    }
    *ox = (int32_t)((int64_t)x * (int32_t)rr / (int32_t)r);
    *oy = (int32_t)((int64_t)y * (int32_t)rr / (int32_t)r);
}

void g7_stick_snap(g7_stick_snap_t *s, int32_t *x, int32_t *y, uint32_t now, uint32_t win)
{
    int32_t cx = *x, cy = *y;
    if (s->valid && now - s->bt < win) {
        int64_t dot = (int64_t)cx * s->bx + (int64_t)cy * s->by;
        if (dot < 0) {
            /* Opposite side inside the window: blanked, however far out
             * (a 48 % overshoot is itself past SNAP_BIG). */
            *x = 0;
            *y = 0;
            s->blanked++;
            return;
        }
    } else {
        s->valid = 0;
    }
    uint32_t r2 = (uint32_t)(cx * cx) + (uint32_t)(cy * cy);
    if (r2 > (uint32_t)G7_STICK_SNAP_BIG * (uint32_t)G7_STICK_SNAP_BIG) {
        s->bx = cx;
        s->by = cy;
        s->bt = now;
        s->valid = 1;
    }
}

int g7_stick_axis_set_cal(g7_stick_axis_t *a, int32_t centre, int32_t span_neg,
                          int32_t span_pos)
{
    if (centre <= G7_STICK_LO || centre >= G7_STICK_HI ||
        span_neg < G7_STICK_CAL_MIN || span_neg > G7_STICK_CAL_MAX ||
        span_pos < G7_STICK_CAL_MIN || span_pos > G7_STICK_CAL_MAX) {
        return -1;
    }
    a->cal = 1;
    a->cal_centre = centre;
    a->centre = centre;
    a->centre_frac = 0;
    a->span_neg = span_neg;
    a->span_pos = span_pos;
    a->pend_pos = a->pend_neg = 0;
    a->phase = G7_STICK_READY;
    return 0;
}

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)(v >> 8);
}

static uint16_t get16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

void g7_stkrec_encode(const g7_stkrec_t *r, uint8_t out[G7_STKREC_SIZE])
{
    for (unsigned i = 0; i < G7_STKREC_SIZE; i++) {
        out[i] = 0;
    }
    out[0] = 'G';
    out[1] = 'S';
    out[2] = G7_STKREC_VERSION;
    out[3] = r->flags;
    for (unsigned k = 0; k < G7_HJC_AXES; k++) {
        put16(&out[4 + 6 * k], r->centre[k]);
        put16(&out[6 + 6 * k], r->span_neg[k]);
        put16(&out[8 + 6 * k], r->span_pos[k]);
    }
    put16(&out[30], g7_lkrec_crc16(out, 30));
}

int g7_stkrec_decode(const uint8_t in[G7_STKREC_SIZE], g7_stkrec_t *r)
{
    int erased = 1;
    for (unsigned i = 0; i < G7_STKREC_SIZE; i++) {
        if (in[i] != 0xFFu) {
            erased = 0;
        }
    }
    if (erased) {
        return 0;
    }
    if (in[0] != 'G' || in[1] != 'S' || in[2] != G7_STKREC_VERSION ||
        get16(&in[30]) != g7_lkrec_crc16(in, 30)) {
        return -1;
    }
    r->flags = in[3];
    for (unsigned k = 0; k < G7_HJC_AXES; k++) {
        r->centre[k] = get16(&in[4 + 6 * k]);
        r->span_neg[k] = get16(&in[6 + 6 * k]);
        r->span_pos[k] = get16(&in[8 + 6 * k]);
    }
    return 1;
}
