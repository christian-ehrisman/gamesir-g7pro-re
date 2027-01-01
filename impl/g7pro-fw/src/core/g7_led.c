/* WS2812 SPI encoding for the RGB chain: see include/g7_led.h. */
#include "g7_led.h"

int g7_led_encode(const uint8_t (*rgb)[3], int n, uint8_t *out)
{
    if (n < 0) {
        n = 0;
    }
    if (n > G7_LED_MAX) {
        n = G7_LED_MAX;
    }
    for (int i = 0; i < n; i++) {
        uint32_t dat = ((uint32_t)rgb[i][1] << 16) | ((uint32_t)rgb[i][0] << 8) |
                       (uint32_t)rgb[i][2];                      /* G R B */
        for (int k = 0; k < G7_LED_BYTES; k++) {
            out[i * G7_LED_BYTES + k] =
                (dat & (1u << (23 - k))) ? (uint8_t)G7_LED_ONE : (uint8_t)G7_LED_ZERO;
        }
    }
    return n * G7_LED_BYTES;
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

int g7_led_parse_rgb(const char *s, uint8_t rgb[3])
{
    while (*s == ' ') {
        s++;
    }
    for (int i = 0; i < 6; i++) {
        if (hexval(s[i]) < 0) {
            return 0;
        }
    }
    if (hexval(s[6]) >= 0) {
        return 0;                                   /* more than 6 digits */
    }
    for (int i = 0; i < 3; i++) {
        rgb[i] = (uint8_t)(hexval(s[2 * i]) * 16 + hexval(s[2 * i + 1]));
    }
    return 6;
}

/* ---- Status ring ------------------------------------------------------ */

void g7_led_state_init(g7_led_state_t *s)
{
    s->cal = 0;
    s->bt = G7_LED_BT_OFF;
    s->pwr = G7_LED_PWR_NORMAL;
    s->bright = G7_LED_BRIGHT;
    s->ev = G7_LED_EV_NONE;
    s->ev_mask = 0;
    s->ev_t0 = 0;
}

void g7_led_event(g7_led_state_t *s, int ev, uint8_t mask, uint32_t now_ms)
{
    s->ev = (uint8_t)ev;
    s->ev_mask = (uint8_t)(mask & G7_LED_ALL);
    s->ev_t0 = now_ms;
}

static uint8_t frac(uint8_t b, unsigned div)
{
    unsigned v = b / div;
    return (uint8_t)(v ? v : 1u);
}

void g7_led_render(g7_led_state_t *s, uint32_t now_ms, uint8_t (*px)[3])
{
    static const uint8_t spin[G7_LED_RING] = {0, 1, 3, 2};  /* clockwise */
    uint8_t b = s->bright ? s->bright : 1u;

    for (int i = 0; i < G7_LED_RING; i++) {
        px[i][0] = px[i][1] = px[i][2] = 0;
    }
    if (s->pwr == G7_LED_PWR_DARK) {
        s->ev = G7_LED_EV_NONE;
        return;
    }
    if (s->pwr == G7_LED_PWR_WAKE) {    /* holding Home to turn on */
        for (int i = 0; i < G7_LED_RING; i++) px[i][G7_LED_A] = b;
        s->ev = G7_LED_EV_NONE;
        return;
    }
    /* Low battery: the BT status in amber (notes/17). */
    const int st = s->pwr == G7_LED_PWR_LOW ? G7_LED_A : G7_LED_W;
    /* Base pattern. */
    if (s->cal == 1u) {
        for (int i = 0; i < G7_LED_RING; i++) px[i][G7_LED_A] = b;
    } else if (s->cal == 2u) {
        unsigned on = spin[(now_ms / G7_LED_SPIN_MS) % G7_LED_RING];
        for (int i = 0; i < G7_LED_RING; i++) {
            px[i][G7_LED_A] = (unsigned)i == on ? b : frac(b, 8);
        }
    } else if (s->bt == G7_LED_BT_CONNECTED) {
        for (int i = 0; i < G7_LED_RING; i++) px[i][st] = frac(b, 2);
    } else if (s->bt == G7_LED_BT_IDLE) {
        /* charging only: looks off until Home (events still show) */
    } else {
        /* User rule 2026-12-26: solid = connected, blink = not connected
         * (connecting, or waiting for Home), fast blink = waiting to be
         * paired, off = off. No dim/steady "radio off" state. */
        uint32_t per = s->bt == G7_LED_BT_PAIR ? G7_LED_PAIR_MS : G7_LED_SEARCH_MS;
        uint8_t v = (now_ms % per) < per / 2u ? frac(b, 2) : 0u;
        for (int i = 0; i < G7_LED_RING; i++) px[i][st] = v;
    }
    /* Event overlay on its pixels. */
    if (s->ev != G7_LED_EV_NONE) {
        uint32_t t = now_ms - s->ev_t0;
        int blink = (s->ev == G7_LED_EV_OK || s->ev == G7_LED_EV_WARN);
        uint32_t len = blink ? 6u * G7_LED_BLINK_MS : G7_LED_HOLD_MS;
        if (t >= len) {
            s->ev = G7_LED_EV_NONE;
            return;
        }
        int amber = (s->ev == G7_LED_EV_WARN || s->ev == G7_LED_EV_OFF);
        uint8_t v = (!blink || (t / G7_LED_BLINK_MS) % 2u == 0u) ? b : 0u;
        for (int i = 0; i < G7_LED_RING; i++) {
            if (s->ev_mask & (1u << i)) {
                px[i][0] = px[i][1] = px[i][2] = 0;
                px[i][amber ? G7_LED_A : G7_LED_W] = v;
            }
        }
    }
}
