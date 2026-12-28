#include <stdio.h>
#include <string.h>
#include "g7_rumble.h"

static int checks, failed;
#define CHECK(c) do { checks++; if (!(c)) { failed++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

/* Amplitude of motor m at time t. */
static int amp_at(g7_rumble_t *r, uint32_t t, int m)
{
    uint8_t a[G7_RUM_N];
    g7_rumble_out(r, t, a);
    return a[m];
}

int main(void)
{
    g7_rumble_t r;
    uint8_t a[G7_RUM_N];

    /* Idle: nothing on. */
    g7_rumble_init(&r);
    CHECK(g7_rumble_out(&r, 0, a) == 0);
    CHECK(a[0] == 0 && a[1] == 0 && a[2] == 0 && a[3] == 0);

    /* Keyboard LED report (1 byte) and short reports are ignored. */
    {
        const uint8_t led[1] = {0x02};
        CHECK(g7_rumble_parse(&r, led, 1, 0) == 0);
        CHECK(g7_rumble_parse(&r, led, 0, 0) == 0);
        CHECK(g7_rumble_parse(&r, NULL, 5, 0) == 0);
        CHECK(r.ignored == 3 && r.accepted == 0);
        CHECK(g7_rumble_out(&r, 10, a) == 0);
    }

    /* SDL GameSir 5-byte format: {en, LT, RT, left(low), right(high)}. */
    {
        const uint8_t sdl[5] = {0x0F, 0x00, 0x00, 0xC0, 0x40};
        CHECK(g7_rumble_parse(&r, sdl, 5, 1000) == 1);
        CHECK(g7_rumble_out(&r, 1000, a) == 1);
        CHECK(a[G7_RUM_LEFT] == 0xC0 && a[G7_RUM_RIGHT] == 0x40);
        CHECK(a[G7_RUM_LT] == 0 && a[G7_RUM_RT] == 0);
        /* Holds until the safety timeout, then stops. */
        CHECK(amp_at(&r, 1000 + G7_RUM_RAW_TIMEOUT_MS - 1, G7_RUM_LEFT) == 0xC0);
        CHECK(amp_at(&r, 1000 + G7_RUM_RAW_TIMEOUT_MS, G7_RUM_LEFT) == 0);
        CHECK(r.active == 0);
    }

    /* A new report refreshes the timeout; an all-zero report stops. */
    {
        const uint8_t on[5] = {0x0F, 0, 0, 10, 20};
        const uint8_t off[5] = {0x0F, 0, 0, 0, 0};
        g7_rumble_parse(&r, on, 5, 0);
        g7_rumble_parse(&r, on, 5, 8000);
        CHECK(amp_at(&r, 15000, G7_RUM_RIGHT) == 20);
        g7_rumble_parse(&r, off, 5, 15010);
        CHECK(g7_rumble_out(&r, 15010, a) == 0);
        CHECK(r.active == 0);
    }

    /* Enable mask: clear bits turn motors off. */
    {
        const uint8_t m[5] = {0x01, 50, 60, 70, 80};   /* right only */
        g7_rumble_parse(&r, m, 5, 0);
        g7_rumble_out(&r, 0, a);
        CHECK(a[G7_RUM_RIGHT] == 80 && a[G7_RUM_LEFT] == 0 && a[G7_RUM_LT] == 0 && a[G7_RUM_RT] == 0);
        const uint8_t t[5] = {0x0C, 50, 60, 70, 80};   /* triggers only */
        g7_rumble_parse(&r, t, 5, 0);
        g7_rumble_out(&r, 0, a);
        CHECK(a[G7_RUM_LT] == 50 && a[G7_RUM_RT] == 60 && a[G7_RUM_LEFT] == 0 && a[G7_RUM_RIGHT] == 0);
    }

    /* Extra bytes up to 7 still use the 5-byte layout (0..255). */
    {
        const uint8_t s7[7] = {0x0F, 0, 0, 200, 0, 9, 9};
        g7_rumble_parse(&r, s7, 7, 0);
        CHECK(amp_at(&r, 5000, G7_RUM_LEFT) == 200);
    }

    /* Xbox One S BT layout, 0..100 scaled to 0..255, with on-time. */
    {
        const uint8_t x[8] = {0x0F, 100, 50, 0, 1, 10, 0, 0};   /* 100 ms */
        CHECK(g7_rumble_parse(&r, x, 8, 2000) == 1);
        g7_rumble_out(&r, 2000, a);
        CHECK(a[G7_RUM_LT] == 255);
        CHECK(a[G7_RUM_RT] == 128);
        CHECK(a[G7_RUM_LEFT] == 0);
        CHECK(a[G7_RUM_RIGHT] == 3);
        CHECK(amp_at(&r, 2099, G7_RUM_LT) == 255);
        CHECK(amp_at(&r, 2100, G7_RUM_LT) == 0);
        CHECK(r.active == 0);
    }

    /* Values above 100 clamp to full. */
    {
        const uint8_t x[8] = {0x02, 0, 0, 200, 0, 1, 0, 0};
        g7_rumble_parse(&r, x, 8, 0);
        CHECK(amp_at(&r, 0, G7_RUM_LEFT) == 255);
    }

    /* On/off/repeat: on 50 ms, off 30 ms, 2 repeats -> 3 pulses. */
    {
        const uint8_t x[8] = {0x02, 0, 0, 100, 0, 5, 3, 2};
        g7_rumble_parse(&r, x, 8, 0);
        int pulses = 0, prev = 0, on_ms = 0;
        for (uint32_t t = 0; t < 400; t++) {
            int v = amp_at(&r, t, G7_RUM_LEFT) != 0;
            if (v && !prev) pulses++;
            on_ms += v;
            prev = v;
        }
        CHECK(pulses == 3);
        CHECK(on_ms == 150);
        CHECK(r.active == 0);
    }

    /* Delay 0 with repeats: one continuous run of (repeat+1) * on. */
    {
        const uint8_t x[8] = {0x01, 0, 0, 0, 100, 2, 0, 3};    /* 20 ms x 4 */
        g7_rumble_parse(&r, x, 8, 100);
        int on_ms = 0, edges = 0, prev = 0;
        for (uint32_t t = 100; t < 300; t++) {
            int v = amp_at(&r, t, G7_RUM_RIGHT) != 0;
            if (v != prev) edges++;
            on_ms += v;
            prev = v;
        }
        CHECK(on_ms == 80);
        CHECK(edges == 2);
    }

    /* SDL's Xbox BT packet: on 0xFF (2.55 s), repeat 0xEB: long continuous. */
    {
        const uint8_t x[8] = {0x0F, 0, 0, 50, 50, 0xFF, 0x00, 0xEB};
        g7_rumble_parse(&r, x, 8, 0);
        CHECK(amp_at(&r, 2549, G7_RUM_LEFT) != 0);
        CHECK(amp_at(&r, 2551, G7_RUM_LEFT) != 0);
        CHECK(amp_at(&r, 60000, G7_RUM_LEFT) != 0);
    }

    /* Zero on-time with amplitudes: nothing plays. */
    {
        const uint8_t x[8] = {0x0F, 0, 0, 50, 50, 0, 0, 0};
        g7_rumble_parse(&r, x, 8, 0);
        CHECK(g7_rumble_out(&r, 0, a) == 0);
    }

    /* A long stall (no out() calls) stops the pattern instead of replaying. */
    {
        const uint8_t x[8] = {0x02, 0, 0, 100, 0, 1, 1, 100};   /* 10 on / 10 off */
        g7_rumble_parse(&r, x, 8, 0);
        CHECK(amp_at(&r, 0, G7_RUM_LEFT) != 0);
        CHECK(amp_at(&r, 100000, G7_RUM_LEFT) == 0);
        CHECK(r.active == 0);
    }

    /* Timer wrap-around. */
    {
        const uint8_t x[5] = {0x0F, 0, 0, 9, 9};
        g7_rumble_parse(&r, x, 5, 0xFFFFFF00u);
        CHECK(amp_at(&r, 0x00000100u, G7_RUM_LEFT) == 9);
    }

    /* Stop clears. */
    g7_rumble_stop(&r);
    CHECK(g7_rumble_out(&r, 0, a) == 0);

    /* Duty map: 0 -> 0, 1 -> about LO, 255 -> HI, monotonic. */
    CHECK(g7_rumble_duty(0) == 0);
    CHECK(g7_rumble_duty(1) >= G7_RUM_DUTY_LO && g7_rumble_duty(1) <= G7_RUM_DUTY_LO + 20);
    CHECK(g7_rumble_duty(255) == G7_RUM_DUTY_HI);
    {
        int mono = 1;
        for (int v = 1; v < 255; v++) {
            if (g7_rumble_duty((uint8_t)(v + 1)) < g7_rumble_duty((uint8_t)v)) mono = 0;
        }
        CHECK(mono);
    }

    printf("test_rumble: %d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
