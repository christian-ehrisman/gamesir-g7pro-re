#include <stdio.h>
#include <string.h>
#include "g7_led.h"

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

int main(void)
{
    uint8_t rgb[G7_LED_MAX + 2][3];
    uint8_t out[(G7_LED_MAX + 2) * G7_LED_BYTES];

    memset(rgb, 0, sizeof rgb);
    rgb[0][0] = 0x80;  /* r MSB */
    rgb[0][1] = 0x01;  /* g LSB */
    rgb[0][2] = 0xFF;  /* b all */
    memset(out, 0xAA, sizeof out);
    CHECK(g7_led_encode((const uint8_t (*)[3])rgb, 1, out) == 24);
    /* G first: 0x01 -> seven zeros then a one. */
    for (int k = 0; k < 7; k++) CHECK(out[k] == G7_LED_ZERO);
    CHECK(out[7] == G7_LED_ONE);
    /* R: 0x80 -> one then seven zeros. */
    CHECK(out[8] == G7_LED_ONE);
    for (int k = 9; k < 16; k++) CHECK(out[k] == G7_LED_ZERO);
    /* B: all ones. */
    for (int k = 16; k < 24; k++) CHECK(out[k] == G7_LED_ONE);
    CHECK(out[24] == 0xAA);                       /* nothing past n */

    /* Clamping. */
    memset(out, 0xAA, sizeof out);
    CHECK(g7_led_encode((const uint8_t (*)[3])rgb, G7_LED_MAX + 2, out) == G7_LED_MAX * 24);
    CHECK(out[G7_LED_MAX * 24] == 0xAA);
    CHECK(g7_led_encode((const uint8_t (*)[3])rgb, -1, out) == 0);

    /* Second pixel lands at offset 24. */
    memset(rgb, 0, sizeof rgb);
    rgb[1][1] = 0x80;
    g7_led_encode((const uint8_t (*)[3])rgb, 2, out);
    CHECK(out[23] == G7_LED_ZERO && out[24] == G7_LED_ONE && out[25] == G7_LED_ZERO);

    uint8_t c[3] = {0, 0, 0};
    CHECK(g7_led_parse_rgb("  ff8001", c) == 6 && c[0] == 0xFF && c[1] == 0x80 && c[2] == 0x01);
    CHECK(g7_led_parse_rgb("A0b0C0", c) == 6 && c[0] == 0xA0 && c[1] == 0xB0 && c[2] == 0xC0);
    CHECK(g7_led_parse_rgb("12345", c) == 0);
    CHECK(g7_led_parse_rgb("1234567", c) == 0);
    CHECK(g7_led_parse_rgb("12345g", c) == 0);
    CHECK(g7_led_parse_rgb("", c) == 0);
    CHECK(g7_led_parse_rgb("102030 rest", c) == 6);

    /* Status ring. */
    g7_led_state_t st;
    uint8_t px[G7_LED_RING][3];
    g7_led_state_init(&st);
    g7_led_render(&st, 0, px);                       /* radio off: blinks like search */
    for (int i = 0; i < G7_LED_RING; i++) CHECK(px[i][G7_LED_W] == G7_LED_BRIGHT / 2 && px[i][G7_LED_A] == 0 && px[i][2] == 0);
    g7_led_render(&st, 700, px);
    for (int i = 0; i < G7_LED_RING; i++) CHECK(px[i][G7_LED_W] == 0);
    st.bt = G7_LED_BT_PAIR;                          /* fast blink 125/125 ms */
    g7_led_render(&st, 100, px);
    CHECK(px[0][G7_LED_W] == G7_LED_BRIGHT / 2);
    g7_led_render(&st, 200, px);
    CHECK(px[0][G7_LED_W] == 0);
    g7_led_render(&st, 1100, px);
    CHECK(px[2][G7_LED_W] == G7_LED_BRIGHT / 2);
    st.pwr = G7_LED_PWR_LOW;                         /* low battery: same, amber */
    g7_led_render(&st, 100, px);
    CHECK(px[0][G7_LED_A] == G7_LED_BRIGHT / 2 && px[0][G7_LED_W] == 0);
    st.pwr = G7_LED_PWR_WAKE;                        /* holding Home to turn on */
    for (uint32_t t = 0; t < 2000; t += 125) {       /* solid amber, any BT state */
        g7_led_render(&st, t, px);
        for (int i = 0; i < G7_LED_RING; i++)
            CHECK(px[i][G7_LED_A] == G7_LED_BRIGHT && px[i][G7_LED_W] == 0 && px[i][2] == 0);
    }
    st.pwr = G7_LED_PWR_NORMAL;
    st.bt = G7_LED_BT_IDLE;                          /* charging only: dark */
    g7_led_render(&st, 100, px);
    for (int i = 0; i < G7_LED_RING; i++) CHECK(px[i][0] == 0 && px[i][1] == 0 && px[i][2] == 0);
    g7_led_event(&st, G7_LED_EV_OK, G7_LED_ALL, 100);   /* events still show */
    g7_led_render(&st, 100, px);
    CHECK(px[0][G7_LED_W] == G7_LED_BRIGHT);
    st.ev = G7_LED_EV_NONE;
    st.bt = G7_LED_BT_CONNECTED;
    g7_led_render(&st, 0, px);
    CHECK(px[3][G7_LED_W] == G7_LED_BRIGHT / 2);
    st.bt = G7_LED_BT_SEARCH;
    g7_led_render(&st, 100, px);
    CHECK(px[0][G7_LED_W] == G7_LED_BRIGHT / 2);
    g7_led_render(&st, 700, px);
    CHECK(px[0][G7_LED_W] == 0);
    st.cal = 1;                                      /* cal overrides BT */
    g7_led_render(&st, 700, px);
    for (int i = 0; i < G7_LED_RING; i++) CHECK(px[i][G7_LED_A] == G7_LED_BRIGHT && px[i][G7_LED_W] == 0);
    st.cal = 2;                                      /* clockwise spinner */
    static const int order[4] = {0, 1, 3, 2};
    for (int step = 0; step < 8; step++) {
        g7_led_render(&st, (uint32_t)step * G7_LED_SPIN_MS + 5u, px);
        int lit = order[step % 4];
        for (int i = 0; i < G7_LED_RING; i++)
            CHECK(px[i][G7_LED_A] == (i == lit ? G7_LED_BRIGHT : G7_LED_BRIGHT / 8));
    }
    st.cal = 0;
    st.bt = G7_LED_BT_CONNECTED;
    /* OK event on all: blink white, then expire back to base. */
    g7_led_event(&st, G7_LED_EV_OK, G7_LED_ALL, 1000);
    g7_led_render(&st, 1000, px);
    CHECK(px[0][G7_LED_W] == G7_LED_BRIGHT && px[0][G7_LED_A] == 0);
    g7_led_render(&st, 1000 + G7_LED_BLINK_MS, px);
    CHECK(px[0][G7_LED_W] == 0);
    g7_led_render(&st, 1000 + 6 * G7_LED_BLINK_MS, px);
    CHECK(st.ev == G7_LED_EV_NONE && px[0][G7_LED_W] == G7_LED_BRIGHT / 2);
    /* OFF event on the left pair only: solid amber left, base on the right. */
    g7_led_event(&st, G7_LED_EV_OFF, G7_LED_LEFT, 5000);
    g7_led_render(&st, 5100, px);
    CHECK(px[0][G7_LED_A] == G7_LED_BRIGHT && px[0][G7_LED_W] == 0);
    CHECK(px[2][G7_LED_A] == G7_LED_BRIGHT);
    CHECK(px[1][G7_LED_W] == G7_LED_BRIGHT / 2 && px[1][G7_LED_A] == 0);
    g7_led_render(&st, 5000 + G7_LED_HOLD_MS, px);
    CHECK(st.ev == G7_LED_EV_NONE && px[0][G7_LED_A] == 0);
    /* Wrap-safe timing across the 32-bit jiffies rollover. */
    g7_led_event(&st, G7_LED_EV_WARN, G7_LED_ALL, 0xFFFFFF00u);
    g7_led_render(&st, 0x10u, px);                   /* 0x110 ms in: blink 1 on */
    CHECK(st.ev == G7_LED_EV_WARN);
    /* Minimum brightness 1 never rounds to off. */
    g7_led_state_init(&st);
    st.bright = 3;
    g7_led_render(&st, 0, px);
    CHECK(px[0][G7_LED_W] == 1);

    printf("test_led: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
