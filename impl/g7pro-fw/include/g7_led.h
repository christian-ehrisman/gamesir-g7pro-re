#ifndef G7_LED_H
#define G7_LED_H

#include <stdint.h>

/* WS2812-style RGB chain (stock: SPI1 DO = PC5, 27-byte table = 9 pixels,
 * notes/07 §4.7).  Each LED bit becomes one SPI byte at 8 MHz, as in the
 * SDK's cpu/br23/led_spi.c: 0x7C = 1 (0.625 us high), 0x60 = 0 (0.25 us
 * high), wire order G R B, MSB first.  The GameSir C2 open firmware found
 * stock's own 0xFC/0xC0 @ 6.7 MHz shows the first pixel one frame late. */
#define G7_LED_MAX     9
#define G7_LED_BYTES   24          /* SPI bytes per pixel */
#define G7_LED_ONE     0x7Cu
#define G7_LED_ZERO    0x60u

/* rgb[i] = {r, g, b}; writes n * 24 bytes to out.  n is clamped to
 * 0..G7_LED_MAX; returns the number of bytes written. */
int g7_led_encode(const uint8_t (*rgb)[3], int n, uint8_t *out);

/* "rrggbb" hex (exactly 6 digits, optional leading spaces) -> rgb.
 * Returns the number of characters consumed after the spaces, 0 on error. */
int g7_led_parse_rgb(const char *s, uint8_t rgb[3]);

/* ---- Status ring (measured 2026-12-22, notes/16) --------------------------
 * The Xbox-button ring is 4 pixels: 0 top-left, 1 top-right, 2 bottom-left,
 * 3 bottom-right.  They are not RGB: byte 1 of a pixel (the "G" wire slot,
 * rgb[i][1]) lights WHITE, byte 2 ("R", rgb[i][0]) AMBER; byte 3 ("B")
 * looked identical to white and is left at 0. */
#define G7_LED_RING      4
#define G7_LED_A         0          /* rgb[] index of amber */
#define G7_LED_W         1          /* rgb[] index of white */
#define G7_LED_ALL       0x0Fu
#define G7_LED_LEFT      0x05u      /* TL + BL */
#define G7_LED_RIGHT     0x0Au      /* TR + BR */
#define G7_LED_BRIGHT    0x40u      /* default level (of 255) */
#define G7_LED_SPIN_MS   200u
#define G7_LED_BLINK_MS  150u       /* OK / WARN: 3 blinks */
#define G7_LED_HOLD_MS   600u       /* ON / OFF: solid */

enum {
    G7_LED_EV_NONE = 0,
    G7_LED_EV_OK,                   /* 3 white blinks: saved */
    G7_LED_EV_WARN,                 /* 3 amber blinks: partly kept / aborted */
    G7_LED_EV_ON,                   /* solid white: a setting turned on */
    G7_LED_EV_OFF,                  /* solid amber: a setting turned off */
};

/* Status (user rule 2026-12-26): CONNECTED solid; OFF (radio not running,
 * outside the middle: Home connects) and SEARCH blink G7_LED_SEARCH_MS;
 * PAIR (no saved host for this switch side) blinks G7_LED_PAIR_MS. */
enum { G7_LED_BT_OFF = 0, G7_LED_BT_SEARCH, G7_LED_BT_CONNECTED, G7_LED_BT_PAIR,
       G7_LED_BT_IDLE };            /* IDLE: charging only, ring dark until Home */
#define G7_LED_SEARCH_MS 1000u      /* blink period: 0.5 s on / 0.5 s off */
#define G7_LED_PAIR_MS   250u       /* fast blink: 4 per second */
/* Power overlay (g7_power): low battery shows the BT pattern in amber
 * instead of white; dark = Home held for off / powering off; WAKE = woken by
 * Home, all four solid amber until the power-on hold is done (user rule
 * 2026-12-29). */
enum { G7_LED_PWR_NORMAL = 0, G7_LED_PWR_LOW, G7_LED_PWR_DARK, G7_LED_PWR_WAKE };

typedef struct {
    uint8_t cal;                    /* 0 idle, 1 wait rest, 2 sweep */
    uint8_t bt;                     /* G7_LED_BT_* */
    uint8_t pwr;                    /* G7_LED_PWR_* */
    uint8_t bright;
    uint8_t ev;
    uint8_t ev_mask;
    uint32_t ev_t0;
} g7_led_state_t;

void g7_led_state_init(g7_led_state_t *s);
void g7_led_event(g7_led_state_t *s, int ev, uint8_t mask, uint32_t now_ms);
/* Pattern for now_ms into px[0..3]; expires a finished event. */
void g7_led_render(g7_led_state_t *s, uint32_t now_ms, uint8_t (*px)[3]);

#endif
