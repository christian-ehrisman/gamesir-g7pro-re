#include <stdio.h>
#include <string.h>
#include "g7_trigger.h"

static int failures;
static int checks;

#define CHECK(cond) do { \
    checks++; \
    if (!(cond)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

static uint16_t xf(uint16_t raw) { return g7_trigger_transform(raw); }

static void feed_n(g7_trigger_t *t, uint16_t v, unsigned n)
{
    for (unsigned i = 0; i < n; i++) {
        (void)g7_trigger_feed(t, v);
    }
}

/* 10 ms ticks: l alternates raw l0/l1, r holds raw rv; returns the new time. */
static uint32_t hold(g7_trigger_t *l, g7_trigger_t *r, uint16_t l0, uint16_t l1,
                     uint16_t rv, unsigned ticks, uint32_t now)
{
    for (unsigned i = 0; i < ticks; i++, now += 10) {
        (void)g7_trigger_feed(l, xf(i & 1u ? l1 : l0));
        (void)g7_trigger_feed(r, xf(rv));
        g7_trigger_common_mode(l, r, now);
    }
    return now;
}

static void test_pipeline(void)
{
    /* Stock factory records read from this controller's EEPROM backup. */
    const uint8_t lt_rec[6] = {0x07, 0xc0, 0x01, 0x84, 0xa6, 0x6a};
    const uint8_t rt_rec[6] = {0x07, 0xc9, 0x01, 0xf1, 0xa6, 0x6a};
    uint16_t r = 0, f = 0;
    CHECK(g7_trigger_parse_stock_cal(lt_rec, &r, &f) == 0 && r == 1984 && f == 388);
    CHECK(g7_trigger_parse_stock_cal(rt_rec, &r, &f) == 0 && r == 1993 && f == 497);
    const uint8_t bad_sent[6] = {0x07, 0xc0, 0x01, 0x84, 0xa6, 0x6b};
    CHECK(g7_trigger_parse_stock_cal(bad_sent, &r, &f) == -1);
    const uint8_t short_span[6] = {0x07, 0xc0, 0x06, 0x00, 0xa6, 0x6a};
    CHECK(g7_trigger_parse_stock_cal(short_span, &r, &f) == -1);
    const uint8_t erased[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
    CHECK(g7_trigger_parse_stock_cal(erased, &r, &f) == -1);

    /* Linearisation: d = 1596 - 160 = 1436, square-law breakpoints. */
    const uint16_t R = 1984, F = 388;
    const uint32_t d = 1436;
    uint16_t bp1 = (uint16_t)(R - d * 1 / 25), bp2 = (uint16_t)(R - d * 4 / 25);
    uint16_t bp4 = (uint16_t)(R - d * 16 / 25), bp5 = (uint16_t)(F + 144);
    CHECK(g7_trigger_linearize(R, F, R) == 0);
    CHECK(g7_trigger_linearize(R, F, 4092) == 0);
    CHECK(g7_trigger_linearize(R, F, R - 1) == 3);   /* steep start: 1023/(5*57) */
    CHECK(g7_trigger_linearize(R, F, bp1) == 204);
    CHECK(g7_trigger_linearize(R, F, bp2) == 409);
    CHECK(g7_trigger_linearize(R, F, bp4) == 818);
    CHECK(g7_trigger_linearize(R, F, bp5) == 1023);
    CHECK(g7_trigger_linearize(R, F, 0) == 1023);
    /* Square law: a quarter of the travel gives about half the output. */
    uint16_t q = g7_trigger_linearize(R, F, (uint16_t)(R - d / 4));
    CHECK(q >= 490 && q <= 520);
    /* Monotonic over the whole domain, never above 1023. */
    {
        uint16_t prev = 0;
        int mono = 1;
        for (int v = 4092; v >= 0; v--) {
            uint16_t o = g7_trigger_linearize(R, F, (uint16_t)v);
            if (o < prev || o > 1023) {
                mono = 0;
            }
            prev = o;
        }
        CHECK(mono);
    }
    /* Degenerate spans fall back to linear / saturate. */
    CHECK(g7_trigger_linearize(1000, 900, 950) == 511);
    CHECK(g7_trigger_linearize(900, 1000, 800) == 1023);

    /* Feed: warm-up, factory cal, live rest + margin. Live values from the
     * controller: LT rest raw 507, full raw 988. */
    g7_trigger_t lt, rt;
    g7_trigger_init(&lt);
    g7_trigger_init(&rt);
    CHECK(g7_trigger_set_cal(&lt, 1984, 388, G7_TRIG_CAL_STOCK) == 0);
    CHECK(g7_trigger_set_cal(&rt, 1993, 497, G7_TRIG_CAL_STOCK) == 0);
    CHECK(g7_trigger_set_cal(&rt, 1000, 900, G7_TRIG_CAL_OURS) == -1);
    CHECK(rt.cal_src == G7_TRIG_CAL_STOCK);
    for (unsigned i = 0; i < 8; i++) {
        CHECK(g7_trigger_feed(&lt, xf(507)) == 0);
    }
    CHECK(lt.ready == 1 && lt.rest == xf(507) && lt.full == 388);
    CHECK(g7_trigger_feed(&lt, xf(507)) == 0);
    CHECK(g7_trigger_feed(&lt, xf(509)) == 0);      /* 8 counts < margin 32 */
    CHECK(g7_trigger_feed(&lt, xf(988)) == 1023);   /* full press */
    uint16_t mid = g7_trigger_feed(&lt, xf(700));
    CHECK(mid > 300 && mid < 1023);
    /* Stock >3 hysteresis: a 3-count wobble does not move the output. */
    uint16_t v700 = xf(700);
    CHECK(g7_trigger_feed(&lt, (uint16_t)(v700 + 3)) == mid);
    CHECK(g7_trigger_feed(&lt, (uint16_t)(v700 + 4)) < mid);
    /* Released further (stopper removed / drift up) -> rest follows. */
    feed_n(&lt, xf(500), G7_TRIG_UP_MS / 10u - 1u);   /* 10 ms samples: 90 ms, not yet */
    CHECK(lt.rest != xf(500));
    feed_n(&lt, xf(500), 1);
    CHECK(lt.rest == xf(500));

    /* Pressed while booting with a factory cal -> stored rest is used. */
    g7_trigger_t pb;
    g7_trigger_init(&pb);
    (void)g7_trigger_set_cal(&pb, 1984, 388, G7_TRIG_CAL_STOCK);
    feed_n(&pb, xf(900), 8);
    CHECK(pb.rest == 1984);
    feed_n(&pb, xf(507), G7_TRIG_UP_MS / 10u);
    CHECK(pb.rest == xf(507));
    /* at 4 ms samples the rest still needs 100 ms above it (25 samples) */
    g7_trigger_t fq;
    g7_trigger_init(&fq);
    (void)g7_trigger_set_cal(&fq, 1984, 388, G7_TRIG_CAL_STOCK);
    uint32_t tq = 1000u;
    for (int i = 0; i < 8; i++, tq += 4u) (void)g7_trigger_feed_ms(&fq, xf(900), tq);
    for (int i = 0; i < 24; i++, tq += 4u) (void)g7_trigger_feed_ms(&fq, xf(507), tq);
    CHECK(fq.rest == 1984);
    (void)g7_trigger_feed_ms(&fq, xf(507), tq);
    CHECK(fq.rest == xf(507));

    /* Uncalibrated: stock default span 512, extended by the deepest press. */
    g7_trigger_t au;
    g7_trigger_init(&au);
    feed_n(&au, xf(507), 8);
    CHECK(au.full == xf(507) - 512);
    CHECK(g7_trigger_feed(&au, xf(700)) == 1023);   /* short default span */
    (void)g7_trigger_feed(&au, xf(988));
    CHECK(au.full == xf(988));
    CHECK(g7_trigger_feed(&au, xf(700)) < 1023);    /* range learned */

    /* Common-mode drift: both triggers sink by 18 raw (as measured live). */
    g7_trigger_init(&lt);
    g7_trigger_init(&rt);
    (void)g7_trigger_set_cal(&lt, 1984, 388, G7_TRIG_CAL_STOCK);
    (void)g7_trigger_set_cal(&rt, 1993, 497, G7_TRIG_CAL_STOCK);
    feed_n(&lt, xf(507), 9);
    feed_n(&rt, xf(502), 9);
    (void)g7_trigger_feed(&lt, xf(525));
    (void)g7_trigger_feed(&rt, xf(520));
    CHECK(lt.lin > 0 && rt.lin > 0);                /* drift reads as a press */
    uint32_t now = 1000;
    for (unsigned i = 0; i < 250; i++, now += 10) {
        (void)g7_trigger_feed(&lt, xf(525));
        (void)g7_trigger_feed(&rt, xf(520));
        g7_trigger_common_mode(&lt, &rt, now);
    }
    CHECK(lt.rezeros == 1 && lt.rest == xf(525) && rt.rest == xf(520));
    CHECK(g7_trigger_feed(&lt, xf(525)) == 0 && g7_trigger_feed(&rt, xf(520)) == 0);
    /* One trigger held lightly (the other at rest) is never re-zeroed. */
    for (unsigned i = 0; i < 500; i++, now += 10) {
        (void)g7_trigger_feed(&lt, xf(560));
        (void)g7_trigger_feed(&rt, xf(520));
        g7_trigger_common_mode(&lt, &rt, now);
    }
    CHECK(lt.rezeros == 1 && lt.lin > 0);
    /* Both held, but by clearly different amounts (LT beyond the solo
     * band): no re-zero either. */
    for (unsigned i = 0; i < 500; i++, now += 10) {
        (void)g7_trigger_feed(&lt, xf(550));
        (void)g7_trigger_feed(&rt, xf(565));
        g7_trigger_common_mode(&lt, &rt, now);
    }
    CHECK(lt.rezeros == 1 && rt.rezeros == 1);

    /* One trigger alone comes back 18 raw short of its power-on rest and
     * stays (live 2026-12-26, cal 2000/96: raw 505 at boot, 523/524 after
     * a full pull, RT unmoved): re-zeroed after 5 s still, not before. */
    g7_trigger_init(&lt);
    g7_trigger_init(&rt);
    (void)g7_trigger_set_cal(&lt, 2000, 96, G7_TRIG_CAL_OURS);
    (void)g7_trigger_set_cal(&rt, 2012, 32, G7_TRIG_CAL_OURS);
    feed_n(&lt, xf(505), 9);
    feed_n(&rt, xf(520), 9);
    CHECK(lt.rest == xf(505) && rt.rest == xf(520));
    now = 100000;
    now = hold(&lt, &rt, 523, 524, 520, 400, now);
    CHECK(lt.rezeros == 0 && lt.lin > 0);            /* 4 s: still a press */
    now = hold(&lt, &rt, 523, 524, 520, 200, now);
    CHECK(lt.rezeros == 1 && rt.rezeros == 0);
    CHECK(lt.rest == xf(523) || lt.rest == xf(524));
    CHECK(g7_trigger_feed(&lt, xf(523)) == 0 && g7_trigger_feed(&lt, xf(524)) == 0);
    /* A light hold that moves (3 raw steps) is never re-zeroed. */
    now = hold(&lt, &rt, 540, 543, 520, 800, now);
    CHECK(lt.rezeros == 1 && lt.lin > 0);
    /* Still and within the band of both rests: followed once more ... */
    now = hold(&lt, &rt, 543, 543, 520, 600, now);
    CHECK(lt.rezeros == 2 && lt.rest == xf(543));
    /* ... but not past SOLO_BAND below the calibrated rest (no ratchet). */
    now = hold(&lt, &rt, 563, 563, 520, 1000, now);
    CHECK(lt.rezeros == 2 && lt.lin > 0);
    /* A real press releases back to rest without any re-zero involved. */
    now = hold(&lt, &rt, 900, 900, 520, 50, now);
    now = hold(&lt, &rt, 543, 543, 520, 5, now);
    CHECK(lt.lin == 0 && lt.rezeros == 2);

    /* Hair trigger, stock defaults (10, 90): press 102, release 920. */
    uint8_t cfg[G7_TRIGGER_CFG_LEN];
    memset(cfg, 0, sizeof(cfg));
    cfg[G7_TRIGGER_CFG_HAIR_PRESS] = 10;
    cfg[G7_TRIGGER_CFG_HAIR_RELEASE] = 90;
    uint16_t hp, hr;
    g7_trigger_hair_thresholds(cfg, &hp, &hr);
    CHECK(hp == 102 && hr == 920);
    cfg[G7_TRIGGER_CFG_HAIR_PRESS] = 0;
    cfg[G7_TRIGGER_CFG_HAIR_RELEASE] = 100;
    g7_trigger_hair_thresholds(cfg, &hp, &hr);
    CHECK(hp == 10 && hr == 1012);

    g7_trigger_hair_t h;
    memset(&h, 0, sizeof(h));
    CHECK(g7_trigger_hair(&h, 1, 102, 920, 0) == 0);
    CHECK(g7_trigger_hair(&h, 1, 102, 920, 50) == 0);
    CHECK(g7_trigger_hair(&h, 1, 102, 920, 150) == 1023);  /* +150 from low */
    CHECK(g7_trigger_hair(&h, 1, 102, 920, 300) == 1023);
    CHECK(g7_trigger_hair(&h, 1, 102, 920, 250) == 1023);  /* -50 < 103 */
    CHECK(g7_trigger_hair(&h, 1, 102, 920, 190) == 0);     /* -110 >= 103 */
    CHECK(g7_trigger_hair(&h, 1, 102, 920, 220) == 0);     /* +30 */
    CHECK(g7_trigger_hair(&h, 1, 102, 920, 300) == 1023);  /* +110 from 190 */
    CHECK(g7_trigger_hair(&h, 1, 102, 920, 1023) == 1023);
    CHECK(g7_trigger_hair(&h, 1, 102, 920, 0) == 0);

    memset(&h, 0, sizeof(h));
    CHECK(g7_trigger_hair(&h, 2, 102, 920, 500) == 0);     /* arms */
    CHECK(g7_trigger_hair(&h, 2, 102, 920, 950) == 1023);
    CHECK(g7_trigger_hair(&h, 2, 102, 920, 500) == 1023);  /* hysteresis */
    CHECK(g7_trigger_hair(&h, 2, 102, 920, 50) == 0);
    CHECK(g7_trigger_hair(&h, 2, 102, 920, 500) == 0);
    CHECK(g7_trigger_hair(&h, 3, 102, 920, 500) == 0);     /* unknown mode */

    /* Output stage with stock default descriptor (5/95 deadzones). */
    memset(cfg, 0, sizeof(cfg));
    cfg[1] = 10; cfg[2] = 1; cfg[3] = 5; cfg[4] = 95; cfg[5] = 0; cfg[6] = 100;
    cfg[12] = 1; cfg[13] = 10; cfg[14] = 90;
    g7_trigger_t o;
    g7_trigger_init(&o);
    o.lin = 40;                                        /* inside 5% deadzone */
    CHECK(g7_trigger_output(&o, cfg, 0) == 0);
    o.lin = 1000;                                      /* past 95% */
    CHECK(g7_trigger_output(&o, cfg, 0) == 1023);
    o.lin = 511;
    uint16_t lin_out = g7_trigger_output(&o, cfg, 0);
    CHECK(lin_out > 480 && lin_out < 540);
    o.lin = 0;
    CHECK(g7_trigger_output(&o, cfg, 1) == 1023);      /* trigger stop */
    cfg[12] = 0x81;                                    /* hair on, dynamic */
    o.lin = 0;
    CHECK(g7_trigger_output(&o, cfg, 0) == 0);
    o.lin = 250;
    CHECK(g7_trigger_output(&o, cfg, 0) == 1023);
    o.lin = 120;
    CHECK(g7_trigger_output(&o, cfg, 0) == 0);

    /* Our EEPROM record. */
    g7_trigrec_t rec = { G7_TRIGREC_F_CAL | G7_TRIGREC_F_HAIR_R,
                         {2064, 2084}, {140, 68} }, back;
    uint8_t buf[G7_TRIGREC_SIZE];
    g7_trigrec_encode(&rec, buf);
    memset(&back, 0, sizeof(back));
    CHECK(g7_trigrec_decode(buf, &back) == 1);
    CHECK(back.flags == rec.flags && back.rest[0] == 2064 && back.rest[1] == 2084 &&
          back.full[0] == 140 && back.full[1] == 68);
    int all_bad = 1;
    for (unsigned i = 0; i < G7_TRIGREC_SIZE; i++) {
        uint8_t c[G7_TRIGREC_SIZE];
        memcpy(c, buf, sizeof(c));
        c[i] ^= 0x01;
        if (g7_trigrec_decode(c, &back) != -1) {
            all_bad = 0;
        }
    }
    CHECK(all_bad);
    memset(buf, 0xff, sizeof(buf));
    CHECK(g7_trigrec_decode(buf, &back) == 0);
}

int main(void)
{
    /* 12-bit inverted hall transform: ((raw << 2) ^ 0xffc) & 0xffff. */
    CHECK(g7_trigger_transform(0) == 0x0FFC);
    CHECK(g7_trigger_transform(0x3FF) == 0x0000);
    CHECK(g7_trigger_transform(1023) == 0x0000);
    CHECK(g7_trigger_transform(0x100) == 0x0BFC);
    CHECK(g7_trigger_transform(0x200) == 0x07FC);

    uint8_t ident[G7_TRIGGER_CFG_LEN];
    memset(ident, 0, sizeof(ident));
    ident[G7_TRIGGER_CFG_ENABLE] = 0;
    ident[G7_TRIGGER_CFG_CURVE_MODE] = (uint8_t)-1;

    /* Curve: disabled identity. */
    CHECK(g7_trigger_curve(ident, 0) == 0);
    CHECK(g7_trigger_curve(ident, 512) == 512);
    CHECK(g7_trigger_curve(ident, 1000) == 1000);

    /* Enable start/end 10%..90%, remap 0..100 -> 0..1023. */
    uint8_t cfg[G7_TRIGGER_CFG_LEN];
    memset(cfg, 0, sizeof(cfg));
    cfg[G7_TRIGGER_CFG_ENABLE] = 1;
    cfg[G7_TRIGGER_CFG_START_PCT] = 10;
    cfg[G7_TRIGGER_CFG_END_PCT] = 90;
    cfg[G7_TRIGGER_CFG_REMAP_LO] = 0;
    cfg[G7_TRIGGER_CFG_REMAP_HI] = 100;
    cfg[G7_TRIGGER_CFG_CURVE_MODE] = (uint8_t)-1;
    CHECK(g7_trigger_curve(cfg, 0) == 0);
    CHECK(g7_trigger_curve(cfg, 102) == 0);       /* start = 10*1023/100 */
    CHECK(g7_trigger_curve(cfg, 103) == 1);       /* (1)*1023/818 = 1 */
    CHECK(g7_trigger_curve(cfg, 920) == 1023);    /* end = 90*1023/100 */
    CHECK(g7_trigger_curve(cfg, 1023) == 1023);   /* clean-room clamp */
    CHECK(g7_trigger_curve(cfg, 511) == 511);     /* (409*1023/818)=511 */

    /* Percent remap hi<lo leaves value unchanged; hi==lo maps nonzero. */
    memset(cfg, 0, sizeof(cfg));
    cfg[G7_TRIGGER_CFG_ENABLE] = 1;
    cfg[G7_TRIGGER_CFG_START_PCT] = 0;
    cfg[G7_TRIGGER_CFG_END_PCT] = 100;
    cfg[G7_TRIGGER_CFG_REMAP_LO] = 20;
    cfg[G7_TRIGGER_CFG_REMAP_HI] = 80;
    cfg[G7_TRIGGER_CFG_CURVE_MODE] = (uint8_t)-1;
    CHECK(g7_trigger_curve(cfg, 0) == 0);
    CHECK(g7_trigger_curve(cfg, 1023) == 818);    /* hiS = 80*1023/100 */
    CHECK(g7_trigger_curve(cfg, 500) ==
          (uint16_t)(204u + (614u * 500u) / 1023u));
    cfg[G7_TRIGGER_CFG_REMAP_LO] = 50;
    cfg[G7_TRIGGER_CFG_REMAP_HI] = 50;
    CHECK(g7_trigger_curve(cfg, 0) == 0);
    CHECK(g7_trigger_curve(cfg, 400) == 511);     /* 50*1023/100 */
    cfg[G7_TRIGGER_CFG_REMAP_LO] = 80;
    cfg[G7_TRIGGER_CFG_REMAP_HI] = 20;
    CHECK(g7_trigger_curve(cfg, 400) == 400);     /* hi<lo unchanged */

    /* 5-node piecewise curve, curve-only (enable=0, mode>=0, curve=1). */
    memset(cfg, 0, sizeof(cfg));
    cfg[G7_TRIGGER_CFG_ENABLE] = 0;
    cfg[G7_TRIGGER_CFG_CURVE_MODE] = 0;
    cfg[G7_TRIGGER_CFG_CURVE_EN] = 1;
    /* nodes: (0,0),(64,96),(128,128),(192,160),(255,255)
     * scaled (integer floor): X = 0,256,513,770,1023
     *                          Y = 0,385,513,641,1023 */
    const uint8_t nodes[10] = {0, 0, 64, 96, 128, 128, 192, 160, 255, 255};
    memcpy(&cfg[G7_TRIGGER_CFG_NODES], nodes, sizeof(nodes));
    CHECK(g7_trigger_curve(cfg, 0) == 0);
    CHECK(g7_trigger_curve(cfg, 128) == 192); /* 128*385/256 = 192 */
    CHECK(g7_trigger_curve(cfg, 256) == 385); /* node 1 exact */
    CHECK(g7_trigger_curve(cfg, 384) ==
          (uint16_t)(385 + ((uint32_t)(384 - 256) * (513 - 385)) / (513 - 256)));
    CHECK(g7_trigger_curve(cfg, 770) == 641); /* node 3 exact */
    CHECK(g7_trigger_curve(cfg, 1023) == 1023);

    /* v < Y0 branch with X0 != 0: nodes (128,64), ... scaled X0=513,Y0=256. */
    memset(cfg, 0, sizeof(cfg));
    cfg[G7_TRIGGER_CFG_CURVE_MODE] = 0;
    cfg[G7_TRIGGER_CFG_CURVE_EN] = 1;
    const uint8_t n2[10] = {128, 64, 255, 255, 255, 255, 255, 255, 255, 255};
    memcpy(&cfg[G7_TRIGGER_CFG_NODES], n2, sizeof(n2));
    CHECK(g7_trigger_curve(cfg, 100) ==
          (uint16_t)((100u * 256u) / 513u));

    /* Tail extrapolation from last node (200,240) to (1023,1023):
     * X4=200*1023/255=802, Y4=240*1023/255=962. */
    memset(cfg, 0, sizeof(cfg));
    cfg[G7_TRIGGER_CFG_CURVE_MODE] = 0;
    cfg[G7_TRIGGER_CFG_CURVE_EN] = 1;
    const uint8_t n3[10] = {0, 0, 64, 64, 128, 128, 160, 200, 200, 240};
    memcpy(&cfg[G7_TRIGGER_CFG_NODES], n3, sizeof(n3));
    CHECK(g7_trigger_curve(cfg, 802) == 962);
    CHECK(g7_trigger_curve(cfg, 1000) ==
          (uint16_t)(962 + (198u * (1023u - 962u)) / (1023u - 802u)));

    /* Curve enabled only when signed b[12] >= 0 and b[15] == 1. */
    memcpy(&cfg[G7_TRIGGER_CFG_NODES], nodes, sizeof(nodes));
    cfg[G7_TRIGGER_CFG_CURVE_MODE] = (uint8_t)-1;
    CHECK(g7_trigger_curve(cfg, 128) == 128);
    cfg[G7_TRIGGER_CFG_CURVE_MODE] = 0;
    cfg[G7_TRIGGER_CFG_CURVE_EN] = 0;
    CHECK(g7_trigger_curve(cfg, 128) == 128);
    cfg[G7_TRIGGER_CFG_CURVE_EN] = 1;
    CHECK(g7_trigger_curve(cfg, 128) == 192);

    test_pipeline();
    printf("test_trigger: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
