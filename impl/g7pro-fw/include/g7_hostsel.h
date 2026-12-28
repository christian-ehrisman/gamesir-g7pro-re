#ifndef G7_HOSTSEL_H
#define G7_HOSTSEL_H

#include <stdint.h>

/* Mode switch (BT / middle / 2.4G) and BT host selection (notes/21).
 *
 * The switch is an analog ladder on PC4 (ADC chA), measured 2026-12-23:
 * dongle/2.4G ~0, middle ~508, Bluetooth ~1017 of 1023 (notes/16 §3).
 * Pairing records carry a role (G7_LKREC_ROLE_*); the controller pages the
 * newest pairing of the role the switch selects:
 *   dongle side         -> ROLE_DONGLE
 *   middle, Bluetooth   -> ROLE_HOST
 * The middle is stock "wired" = USB only: the radio never runs there
 * (app_main.c g7_wired_switch / start site), leaving it waits for Home, and
 * the pad is off unless plugged in (G7_PWR_OFF_WIRED). */

#define G7_SW_DONGLE   0u
#define G7_SW_MIDDLE   1u
#define G7_SW_BT       2u
#define G7_SW_UNKNOWN  3u

#define G7_SW_TH_LO    254   /* dongle | middle */
#define G7_SW_TH_HI    762   /* middle | BT */
#define G7_SW_HYST     48    /* must cross a threshold by this to leave a zone */
#define G7_SW_STABLE   4u    /* equal samples in a row before a change counts */

typedef struct {
    uint8_t pos;    /* accepted position, G7_SW_UNKNOWN until first stable */
    uint8_t cand;   /* candidate position */
    uint8_t n;      /* consecutive samples of cand */
    int16_t raw;    /* last raw sample (diagnostics) */
} g7_modesw_t;

void g7_modesw_init(g7_modesw_t *s);
/* Zone of `raw` (0..1023); with prev != UNKNOWN, staying in prev unless raw is
 * past the threshold by G7_SW_HYST.  raw < 0 (ADC timeout) returns prev. */
unsigned g7_modesw_classify(int raw, unsigned prev);
/* Feed one sample; returns 1 when the accepted position changes (also the
 * first time it becomes known), else 0. */
int g7_modesw_step(g7_modesw_t *s, int raw);
/* Pairing role for a switch position (UNKNOWN -> HOST). */
uint8_t g7_modesw_role(unsigned pos);
const char *g7_modesw_name(unsigned pos);

/* Newest used slot with the given role, or -1. */
int g7_hostsel_pick(const uint8_t *used, const uint8_t *role, const uint32_t *seq,
                    unsigned n, uint8_t want);

#endif
