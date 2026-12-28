#ifndef G7_RUMBLE_H
#define G7_RUMBLE_H

/* Host rumble requests -> per-motor amplitude (hardware independent).
 *
 * Output report 3 carries rumble from the host. Two layouts are accepted;
 * the payload length (bytes after the report ID) picks the format:
 *
 *   5..7 B  SDL GameSir (3537:1022, SDL_hidapi_gamesir.c):
 *           [enable][LT][RT][left][right], amplitudes 0..255, no duration.
 *           A safety timeout stops a request that is never cleared.
 *   >= 8 B  Xbox One S Bluetooth (045E:02FD):
 *           [enable][LT][RT][left][right][on 10ms][off 10ms][repeat],
 *           amplitudes 0..100. On for on*10 ms, off for off*10 ms,
 *           repeated `repeat` more times.
 *   1 B     keyboard LED output report (same ID 3 in the keyboard
 *           collection): not rumble, ignored.
 *
 * Enable bits (both layouts): 0 right, 1 left, 2 RT, 3 LT. A motor whose bit
 * is clear is off. Left is the strong/low-frequency grip motor, right the
 * weak/high-frequency one. */

#include <stddef.h>
#include <stdint.h>

enum { G7_RUM_LEFT, G7_RUM_RIGHT, G7_RUM_LT, G7_RUM_RT, G7_RUM_N };

/* 5-byte layout has no duration: stop if not refreshed (notes/16). */
#define G7_RUM_RAW_TIMEOUT_MS 10000u

/* Amplitude 1..255 -> duty lo..hi (1/10000); 0 -> 0. Stock 0x1e16ee2 table
 * maps the host byte to 3500..8000 (ERM start threshold .. cap). */
#define G7_RUM_DUTY_LO 3500u
#define G7_RUM_DUTY_HI 8000u

typedef struct {
    uint8_t amp[G7_RUM_N];   /* 0..255 while running */
    uint8_t active;
    uint8_t timed;           /* 1 = Xbox on/off/repeat timing */
    uint8_t on_phase;
    uint8_t repeats_left;
    uint16_t on_ms;
    uint16_t off_ms;
    uint32_t t0;             /* start of the current phase */
    uint32_t accepted;       /* reports accepted (diagnostic) */
    uint32_t ignored;        /* reports ignored (LED / short) */
} g7_rumble_t;

void g7_rumble_init(g7_rumble_t *r);
void g7_rumble_stop(g7_rumble_t *r);

/* d/n: output report 3 payload without the report ID. Returns 1 when it was
 * a rumble request (state replaced), 0 when ignored. */
int g7_rumble_parse(g7_rumble_t *r, const uint8_t *d, size_t n, uint32_t now_ms);

/* Advance timing; writes the current amplitude per motor (0 when off).
 * Returns 1 while any motor is on. */
int g7_rumble_out(g7_rumble_t *r, uint32_t now_ms, uint8_t amp[G7_RUM_N]);

/* Amplitude 0..255 -> MCPWM duty 0..10000. */
uint16_t g7_rumble_duty(uint8_t amp);

#endif
