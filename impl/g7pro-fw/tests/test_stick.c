#include <stdio.h>
#include <string.h>
#include "g7_stick.h"

static int failures;
static int checks;

#define CHECK(cond) do { \
    checks++; \
    if (!(cond)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

static void frame(uint8_t *f, uint8_t id, uint16_t v)
{
    f[0] = id;
    f[1] = (uint8_t)(v >> 8);
    f[2] = (uint8_t)v;
    f[3] = g7_hjc_crc8(f, 3);
}

static void feed(g7_hjc_t *h, uint8_t id, uint16_t v)
{
    uint8_t f[4];
    frame(f, id, v);
    for (int i = 0; i < 4; i++) {
        g7_hjc_byte(h, f[i]);
    }
}


static void test_axis(void)
{
    g7_stick_axis_t a;
    uint32_t t = 1000;
    g7_stick_axis_init(&a);

    /* Implausible values while learning are skipped. */
    CHECK(g7_stick_axis_read(&a, 2000, t) == 0 && a.phase == G7_STICK_NEW);
    /* Settle 1 s, then learn 1 s at 100 Hz. */
    for (int i = 0; i <= 100; i++, t += 10) {
        CHECK(g7_stick_axis_read(&a, 16000 + (i & 1) * 10, t) == 0);
    }
    CHECK(a.phase == G7_STICK_LEARNING);
    /* One odd reading is ignored (after the first sample of the mean). */
    g7_stick_axis_read(&a, 16000, t); t += 10;
    g7_stick_axis_read(&a, 17000, t); t += 10;
    CHECK(a.restarts == 0);
    for (int i = 0; i < 101; i++, t += 10) {
        (void)g7_stick_axis_read(&a, 16000 + (i & 1) * 10, t);
    }
    CHECK(a.phase == G7_STICK_READY && a.centre >= 16000 && a.centre <= 16010);

    /* At rest: ~0. Half span: ~half output. Beyond SPAN0-MARGIN: full. */
    int32_t c = a.centre;
    int32_t v = g7_stick_axis_read(&a, c, t); t += 10;
    CHECK(v > -50 && v < 50);
    v = g7_stick_axis_read(&a, c + (G7_STICK_SPAN0 - G7_STICK_MARGIN) / 2, t); t += 10;
    CHECK(v > 16000 && v < 16800);
    v = g7_stick_axis_read(&a, c - (G7_STICK_SPAN0 - G7_STICK_MARGIN), t); t += 10;
    CHECK(v == -32767);

    /* Travel past the span commits after 200 ms, then full needs more. */
    for (int i = 0; i < 25; i++, t += 10) {
        (void)g7_stick_axis_read(&a, c + 11000, t);
    }
    CHECK(a.span_pos == 11000 && a.span_neg == G7_STICK_SPAN0);
    v = g7_stick_axis_read(&a, c + 9000, t); t += 10;
    CHECK(v > 27000 && v < 29000);

    /* A click drops the pending extreme and blocks learning for 200 ms. */
    for (int i = 0; i < 5; i++, t += 10) {
        (void)g7_stick_axis_read(&a, c - 12000, t);
    }
    g7_stick_axis_hold(&a, t);
    for (int i = 0; i < 15; i++, t += 10) {
        (void)g7_stick_axis_read(&a, c - 12000, t);
    }
    CHECK(a.span_neg == G7_STICK_SPAN0);

    /* Slow re-centre follows drift of 100 within ~10 s. */
    g7_stick_axis_init(&a);
    a.phase = G7_STICK_READY;
    a.centre = 16000;
    for (int i = 0; i < 3000; i++, t += 10) {
        (void)g7_stick_axis_read(&a, 16100, t);
    }
    CHECK(a.centre >= 16095 && a.centre <= 16100);
    v = g7_stick_axis_read(&a, 16100, t);
    CHECK(v > -400 && v < 400);
    /* hold_centre (partner deflected): an offset within RECENTRE is not
     * followed. */
    int32_t c0 = a.centre;
    a.hold_centre = 1;
    for (int i = 0; i < 3000; i++, t += 10) {
        (void)g7_stick_axis_read(&a, c0 - 250, t);
    }
    CHECK(a.centre == c0);
    a.hold_centre = 0;

    /* Radial: inside the dead zone 0, edge full, diagonal clamped. */
    int32_t ox, oy;
    g7_stick_radial(1000, 1000, G7_STICK_INNER, &ox, &oy);
    CHECK(ox == 0 && oy == 0);
    g7_stick_radial(32767, 0, G7_STICK_INNER, &ox, &oy);
    CHECK(ox == 32767 && oy == 0);
    g7_stick_radial(32767, -32767, G7_STICK_INNER, &ox, &oy);
    CHECK(ox > 23000 && ox < 23300 && oy < -23000 && oy > -23300);
    g7_stick_radial(0, -16384, G7_STICK_INNER, &ox, &oy);
    CHECK(ox == 0 && oy < -15500 && oy > -15700);
    /* Snapback: full up, release overshoots down within 60 ms -> 0. */
    g7_stick_snap_t sn = {0};
    int32_t sx = 0, sy = 32767;
    g7_stick_snap(&sn, &sx, &sy, 100, 60u);
    CHECK(sx == 0 && sy == 32767 && sn.valid);
    sx = 300; sy = -9000;
    g7_stick_snap(&sn, &sx, &sy, 120, 60u);
    CHECK(sx == 0 && sy == 0 && sn.blanked == 1);
    sx = 0; sy = -20000;               /* big overshoot: still blanked */
    g7_stick_snap(&sn, &sx, &sy, 125, 60u);
    CHECK(sy == 0 && sn.blanked == 2);
    sx = 0; sy = 5000;                 /* same side as before: kept */
    g7_stick_snap(&sn, &sx, &sy, 130, 60u);
    CHECK(sy == 5000);
    sx = 0; sy = -9000;                /* opposite, but window over */
    g7_stick_snap(&sn, &sx, &sy, 170, 60u);
    CHECK(sy == -9000 && !sn.valid);
    sx = 0; sy = -9000;
    g7_stick_snap(&sn, &sx, &sy, 175, 60u);
    CHECK(sy == -9000);
    sx = 0; sy = 30000;                /* window 0: never blanks */
    g7_stick_snap(&sn, &sx, &sy, 200, 0u);
    sx = 0; sy = -9000;
    g7_stick_snap(&sn, &sx, &sy, 201, 0u);
    CHECK(sy == -9000);
    CHECK(g7_isqrt(1073676289u) == 32767u && g7_isqrt(0) == 0 && g7_isqrt(99) == 9);
}

static void test_cal(void)
{
    g7_stick_axis_t a;
    g7_stick_axis_init(&a);
    CHECK(g7_stick_axis_set_cal(&a, 16000, 5000, 10000) == -1 && !a.cal);
    CHECK(g7_stick_axis_set_cal(&a, 30000, 9000, 10000) == -1);
    CHECK(g7_stick_axis_set_cal(&a, 16000, 9400, 10400) == 0);
    CHECK(a.cal && a.phase == G7_STICK_READY && a.centre == 16000);
    /* Ready at once; full output MARGIN before each stored span. */
    CHECK(g7_stick_axis_read(&a, 16000 + 10000, 10) == 32767);
    int32_t v = g7_stick_axis_read(&a, 16000 - 4500, 20);
    CHECK(v < -16300 && v > -16500);
    /* No span learning when calibrated. */
    for (uint32_t t = 30; t < 1000; t += 10) {
        (void)g7_stick_axis_read(&a, 16000 + 12000, t);
    }
    CHECK(a.span_pos == 10400);
    /* Relearn keeps the stored centre. */
    a.centre = 16300;
    g7_stick_axis_relearn(&a);
    CHECK(a.centre == 16000 && a.phase == G7_STICK_READY);

    /* Record round-trip, erased, corrupt. */
    g7_stkrec_t r, d;
    uint8_t page[G7_STKREC_SIZE];
    memset(&r, 0, sizeof(r));
    r.flags = G7_STKREC_F_CAL;
    for (int k = 0; k < 4; k++) {
        r.centre[k] = (uint16_t)(15900 + k);
        r.span_neg[k] = (uint16_t)(9000 + k);
        r.span_pos[k] = (uint16_t)(11000 + k);
    }
    g7_stkrec_encode(&r, page);
    CHECK(page[0] == 'G' && page[1] == 'S' && page[2] == 1);
    memset(&d, 0, sizeof(d));
    CHECK(g7_stkrec_decode(page, &d) == 1 && d.flags == 1);
    CHECK(d.centre[3] == 15903 && d.span_neg[2] == 9002 && d.span_pos[1] == 11001);
    page[10] ^= 1;
    CHECK(g7_stkrec_decode(page, &d) == -1);
    memset(page, 0xFF, sizeof(page));
    CHECK(g7_stkrec_decode(page, &d) == 0);
}

int main(void)
{
    g7_hjc_t h;
    uint16_t v = 0;

    /* CRC8 poly 0x31 init 0: "123456789" check value is 0xA2. */
    CHECK(g7_hjc_crc8((const uint8_t *)"123456789", 9) == 0xA2);

    g7_hjc_init(&h);
    CHECK(g7_hjc_take(&h, G7_HJC_LX, &v) == 0);

    /* Junk before the first frame: no bad count until synced. */
    g7_hjc_byte(&h, 0x12);
    g7_hjc_byte(&h, 0xAA);
    g7_hjc_byte(&h, 0x99);
    feed(&h, 0xAA, 16000);
    feed(&h, 0x55, 16100);
    feed(&h, 0xCC, 16200);
    feed(&h, 0x33, 16300);
    CHECK(h.frames == 4 && h.bad == 0 && h.bytes == 19);
    CHECK(h.raw[G7_HJC_LX] == 16000 && h.raw[G7_HJC_LY] == 16100);
    CHECK(h.raw[G7_HJC_RX] == 16200 && h.raw[G7_HJC_RY] == 16300);
    CHECK(h.seen == 0x0F);

    /* Mean since the last take, rounded. */
    feed(&h, 0xAA, 16003);
    CHECK(g7_hjc_take(&h, G7_HJC_LX, &v) == 1 && v == 16002);
    CHECK(g7_hjc_take(&h, G7_HJC_LX, &v) == 0 && v == 16002);

    /* Corrupt byte inside a frame: one bad, re-sync on the next frame. */
    uint8_t f[4];
    frame(f, 0xAA, 17000);
    f[2] ^= 0x01;
    for (int i = 0; i < 4; i++) {
        g7_hjc_byte(&h, f[i]);
    }
    feed(&h, 0x55, 16101);
    CHECK(h.bad == 1 && h.raw[G7_HJC_LY] == 16101 && h.raw[G7_HJC_LX] == 16003);

    /* A value byte that looks like an ID must not break the next frame. */
    feed(&h, 0xAA, 0x33AA);       /* 13226: jump 2777 < 4096, accepted */
    feed(&h, 0xCC, 0x55CC & 0x7FFF);  /* 21964: jump 5764 -> held */
    CHECK(h.raw[G7_HJC_LX] == 0x33AA);
    CHECK(h.raw[G7_HJC_RX] == 16200);
    feed(&h, 0xCC, 21900);        /* agrees within 1024: accepted */
    CHECK(h.raw[G7_HJC_RX] == 21900);
    CHECK(h.bad == 1);

    /* A one-off jump that is never confirmed is dropped. */
    feed(&h, 0x33, 30000);
    feed(&h, 0x33, 16310);
    CHECK(h.raw[G7_HJC_RY] == 16310);
    feed(&h, 0x33, 2000);
    feed(&h, 0x33, 30000);        /* new candidate, previous one counted */
    CHECK(h.glitches == 1 && h.raw[G7_HJC_RY] == 16310);

    /* Bit 15 set: frame counted, value skipped. */
    uint32_t fr = h.frames;
    feed(&h, 0xAA, 0x8001);
    CHECK(h.frames == fr + 1 && h.hibit == 1 && h.raw[G7_HJC_LX] == 0x33AA);

    /* min / max tracking. */
    CHECK(h.min[G7_HJC_LX] == 0x33AA && h.max[G7_HJC_LX] == 16003);
    g7_hjc_reset_minmax(&h);
    CHECK(h.min[G7_HJC_LX] == 0xFFFF && h.max[G7_HJC_LX] == 0);

    test_axis();
    test_cal();
    printf("test_stick: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
