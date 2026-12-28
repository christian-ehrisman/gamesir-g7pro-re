#ifndef G7_STICK_H
#define G7_STICK_H

#include <stdint.h>

/* hjc723 stick chip stream parser (host-testable core).
 *
 * The chip streams 4-byte frames [ID, value_hi, value_lo, CRC8] on UART2 RX
 * (PA3) by itself; CRC8 is poly 0x31, init 0, over the first 3 bytes.
 * IDs: 0xAA = LX, 0x55 = LY, 0xCC = RX, 0x33 = RY (stock ISR 0x1e56846).
 * Values are 15 bit (rest ~16384); a value with bit 15 set is skipped
 * (stock stores 0 there, which drags a learned centre).
 *
 * Framing, CRC and the glitch filter are adapted from the GameSir C2 open
 * firmware (third_party/c2-open-firmware, drivers/hjc_stick.c, Apache-2.0):
 * a sliding 4-byte window that re-syncs byte by byte; a value jumping more
 * than G7_HJC_JUMP from the last accepted one is held until a second frame
 * agrees within G7_HJC_AGREE (a corrupt frame passing CRC by chance is a
 * one-off, a real flick repeats ~1 ms later). */

#define G7_HJC_AXES   4
#define G7_HJC_LX     0
#define G7_HJC_LY     1
#define G7_HJC_RX     2
#define G7_HJC_RY     3
#define G7_HJC_JUMP   4096
#define G7_HJC_AGREE  1024

typedef struct {
    uint8_t  w[4], n, synced;
    uint8_t  seen;              /* bit i: axis i has had a value */
    uint8_t  cand_ok;
    uint16_t raw[G7_HJC_AXES];  /* last accepted value */
    uint16_t cand[G7_HJC_AXES];
    uint16_t min[G7_HJC_AXES], max[G7_HJC_AXES];   /* since last reset */
    uint32_t sum[G7_HJC_AXES];  /* accepted values since the last take */
    uint16_t cnt[G7_HJC_AXES];
    uint32_t bytes, frames, bad, glitches, hibit;
} g7_hjc_t;

void g7_hjc_init(g7_hjc_t *h);
uint8_t g7_hjc_crc8(const uint8_t *p, int n);
void g7_hjc_byte(g7_hjc_t *h, uint8_t b);
/* Mean of the values since the last take (rounded); 0 if none (out keeps
 * its previous value).  Caller serialises against the byte feeder. */
int g7_hjc_take(g7_hjc_t *h, int axis, uint16_t *out);
void g7_hjc_reset_minmax(g7_hjc_t *h);

/* ---- Axis processing (adapted from C2 drivers/stick_axis.c, Apache-2.0) --
 * Raw 15-bit value -> -32767..32767 (raw direction; the target flips LY and
 * RX like stock 0x1e08d62/0x1e08e52).  Centre: values must arrive for
 * SETTLE ms, then the mean over LEARN ms with the stick still (3 readings in
 * a row off by more than STILL restart it).  Afterwards a slow re-centre
 * (~10 s time constant at 100 Hz) while within RECENTRE of the centre
 * follows drift.  Scale per direction: full output MARGIN before the
 * furthest travel seen, starting from SPAN0 (below every measured half
 * travel, 9600..12400 on this unit, so full output is always reachable);
 * a new extreme commits after COMMIT ms without a stick click (a click
 * presses the magnet past the travel). */
#define G7_STICK_SETTLE_MS   1000u
#define G7_STICK_LEARN_MS    1000u
#define G7_STICK_HOLD_MS     200u
#define G7_STICK_COMMIT_MS   200u
#define G7_STICK_STILL       300
#define G7_STICK_LO          8000
#define G7_STICK_HI          24000
#define G7_STICK_RECENTRE    400
#define G7_STICK_MARGIN      400
#define G7_STICK_SPAN0       9000
#define G7_STICK_INNER       1600   /* radial dead zone, of 32767 (~5 %) */

enum { G7_STICK_NEW, G7_STICK_SETTLING, G7_STICK_LEARNING, G7_STICK_READY };

typedef struct {
    int32_t  centre, centre_frac;
    int32_t  span_pos, span_neg;
    int32_t  pend_pos, pend_neg;
    uint32_t t0, pend_t0, hold_t0;
    uint32_t rest_sum;
    uint16_t rest_n, restarts;
    uint8_t  phase, odd, hold;
    uint8_t  cal;                /* stored calibration: no learning */
    uint8_t  hold_centre;        /* set by the caller while the partner axis
                                  * is off centre: no slow re-centring (a
                                  * held stick's small sideways offset must
                                  * not become the centre) */
    int32_t  cal_centre;
} g7_stick_axis_t;

void g7_stick_axis_init(g7_stick_axis_t *a);
void g7_stick_axis_relearn(g7_stick_axis_t *a);
int32_t g7_stick_axis_read(g7_stick_axis_t *a, int32_t raw, uint32_t now);
void g7_stick_axis_hold(g7_stick_axis_t *a, uint32_t now);
/* Stored calibration (raw units): centre and travel each way.  The axis is
 * ready at once, spans stay fixed; slow re-centring still follows drift.
 * Returns -1 (unchanged) unless G7_STICK_LO < centre < G7_STICK_HI and
 * G7_STICK_CAL_MIN <= span <= G7_STICK_CAL_MAX. */
#define G7_STICK_CAL_MIN     6000
#define G7_STICK_CAL_MAX     16000
int g7_stick_axis_set_cal(g7_stick_axis_t *a, int32_t centre, int32_t span_neg,
                          int32_t span_pos);

/* Our persisted stick record (EEPROM 0x1FA0, 32 bytes, CRC16 like g7_lkrec):
 * 'G','S', ver, flags (bit0 valid), then per axis LX,LY,RX,RY: LE u16
 * centre, span_neg, span_pos (bytes 4..27), zero pad, CRC16 LE @30. */
#define G7_STKREC_ADDR      0x1FA0u
#define G7_STKREC_SIZE      32u
#define G7_STKREC_VERSION   1u
#define G7_STKREC_F_CAL     0x01u
typedef struct {
    uint8_t  flags;
    uint16_t centre[G7_HJC_AXES], span_neg[G7_HJC_AXES], span_pos[G7_HJC_AXES];
} g7_stkrec_t;
void g7_stkrec_encode(const g7_stkrec_t *r, uint8_t out[G7_STKREC_SIZE]);
/* 1 valid, 0 erased (all 0xFF), -1 corrupt. */
int g7_stkrec_decode(const uint8_t in[G7_STKREC_SIZE], g7_stkrec_t *r);
/* Radial dead zone `inner`, rescaled to full, clamped to the unit circle. */
void g7_stick_radial(int32_t x, int32_t y, int32_t inner, int32_t *ox, int32_t *oy);
uint32_t g7_isqrt(uint32_t n);

/* Anti-snapback, per stick (x, y after the radial stage).  A released
 * stick overshoots past the centre for 1-2 ticks (measured: raw LY ~900,
 * HID 10-48 % of full scale for 30-80 ms, 2026-12-21).  For `win` ms
 * (default SNAP_MS) after the stick was
 * more than half out, output on the opposite side of the centre (negative
 * dot product with that last big vector) is replaced by 0.  A deliberate
 * flick through the centre loses at most `win` ms of the far side. */
#define G7_STICK_SNAP_MS     100u  /* default window; 0 disables */
#define G7_STICK_SNAP_BIG    16384

typedef struct {
    int32_t  bx, by;     /* the last vector with r > SNAP_BIG */
    uint32_t bt;         /* when */
    uint8_t  valid;
    uint32_t blanked;    /* ticks blanked (diagnostic) */
} g7_stick_snap_t;

void g7_stick_snap(g7_stick_snap_t *s, int32_t *x, int32_t *y, uint32_t now, uint32_t win);

#endif
