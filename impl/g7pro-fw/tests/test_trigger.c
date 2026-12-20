#include <stdio.h>
#include <string.h>
#include "g7_trigger.h"

static int failures;
static int checks;

#define CHECK(cond) do { \
    checks++; \
    if (!(cond)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

int main(void)
{
    /* 12-bit inverted hall transform: ((raw << 2) ^ 0xffc) & 0xffff. */
    CHECK(g7_trigger_transform(0) == 0x0FFC);
    CHECK(g7_trigger_transform(0x3FF) == 0x0000);
    CHECK(g7_trigger_transform(1023) == 0x0000);
    CHECK(g7_trigger_transform(0x100) == 0x0BFC);
    CHECK(g7_trigger_transform(0x200) == 0x07FC);

    /* Filter: first 8 calls return 0 (warm-up), then sum>>3 average. */
    g7_trigger_t tr;
    g7_trigger_init(&tr);
    CHECK(tr.endstop == 1);
    for (unsigned i = 0; i < 8; i++) {
        CHECK(g7_trigger_filter_step(&tr.filter, 100) == 0);
    }
    CHECK(tr.filter.ready == 1 && tr.filter.count == 0);
    CHECK(g7_trigger_filter_step(&tr.filter, 100) == 100);
    /* 7 old samples of 100 + one new sample of 0 -> (700)>>3 = 87. */
    CHECK(g7_trigger_filter_step(&tr.filter, 0) == 87);
    /* Deadband: stored value updates when |avg - stored| > 3. */
    /* After warm-up, first ready call avg=100 sets value=100; next call
     * (seven 100s + one 0) returns 87 and updates value to 87. */
    CHECK(tr.filter.value == 87);
    /* Feed 8 samples of 100 then verify stored deadband holds small changes. */
    g7_trigger_filter_t f;
    g7_trigger_filter_init(&f);
    for (unsigned i = 0; i < 8; i++) {
        (void)g7_trigger_filter_step(&f, 1000);
    }
    CHECK(f.value == 0); /* warm-up never stores */
    CHECK(g7_trigger_filter_step(&f, 1000) == 1000);
    CHECK(f.value == 1000);
    /* New sample 1008 -> avg=(7*1000+1008)>>3=1001, diff 1 <= 3: stored
     * value stays 1000 while return is the new average. */
    CHECK(g7_trigger_filter_step(&f, 1008) == 1001);
    CHECK(f.value == 1000);
    /* New sample 900 -> avg ~= 987, diff 13 > 3: stored updates. */
    uint16_t avg = g7_trigger_filter_step(&f, 900);
    CHECK(avg == 988);
    CHECK(f.value == 988);

    /* End-stop clears when filtered raw >= 13. */
    g7_trigger_t t2;
    g7_trigger_init(&t2);
    uint8_t ident[G7_TRIGGER_CFG_LEN];
    memset(ident, 0, sizeof(ident));
    ident[G7_TRIGGER_CFG_ENABLE] = 0;
    ident[G7_TRIGGER_CFG_CURVE_MODE] = (uint8_t)-1;
    /* Fill filter with xformed=0 (high raw 1023) -> filtered raw stays 0. */
    for (unsigned i = 0; i < 9; i++) {
        (void)g7_trigger_process(&t2, 1023, ident);
    }
    CHECK(t2.endstop == 1);
    /* Now xformed = 100 (raw = (100 ^ 0xffc) >> 2 = 0x3bf? compute) */
    uint16_t raw100 = (uint16_t)((100u ^ 0xFFCu) >> 2);
    CHECK(g7_trigger_transform(raw100) == 100);
    for (unsigned i = 0; i < 8; i++) {
        (void)g7_trigger_process(&t2, raw100, ident);
    }
    CHECK(t2.endstop == 0);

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

    printf("test_trigger: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
