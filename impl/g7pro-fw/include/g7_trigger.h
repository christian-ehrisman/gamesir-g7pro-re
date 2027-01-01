#ifndef G7_TRIGGER_H
#define G7_TRIGGER_H

#include <stdint.h>

/* Hall-effect trigger pipeline (notes/13-hall-triggers.md).
 *
 * Stock controller v2.55, per scan (joypadtask, 0x1e16d6c):
 *   raw 10-bit ADC (LT = ch6 PB3, RT = ch9 PB10; pressing RAISES raw)
 *     -> g7_trigger_transform()   ((raw << 2) ^ 0xffc) = 4092 - 4*raw, so
 *                                  pressing LOWERS the value
 *     -> filter 0x1e167b4: 8-sample mean, >3 hysteresis, then calibration
 *        and a 5-segment square-root linearisation to 0..1023
 *        (g7_trigger_linearize)
 *     -> curve/deadzone/output-range descriptor 0x1e16b6e (g7_trigger_curve,
 *        profile +0xcc LT / +0xe8 RT)
 *     -> hair trigger 0x1e11c3c (g7_trigger_hair) when desc[12] bit7 is set
 *        and the trigger stop is not engaged
 *     -> nonzero output sets virtual key1 bits 12/13; trigger-stop
 *        micro-switches (key1 bits 29/30) force 1023.
 *
 * Calibration {rest, full} comes from (priority) our EEPROM record 0x1F80,
 * the stock factory record (EEPROM 0x1740 LT / 0x1760 RT, read-only), or is
 * learned at runtime like stock's uncalibrated path.  Drift handling: stock
 * hysteresis + rest margin, plus live rest tracking and a common-mode
 * re-zero (both triggers drift together, observed +17..19 raw). */

#define G7_TRIGGER_CFG_LEN 28u

/* Byte offsets inside the 28-byte trigger descriptor (profile +0xcc/+0xe8).
 * Nexus names in comments (HJC.GameSir.Nexus2_0.dll backing fields). */
#define G7_TRIGGER_CFG_ENABLE       2u   /* ==1 enables scaling/remap */
#define G7_TRIGGER_CFG_START_PCT    3u   /* beginDeadzone, default 5 */
#define G7_TRIGGER_CFG_END_PCT      4u   /* endDeadzone, default 95 */
#define G7_TRIGGER_CFG_REMAP_LO     5u   /* output range low %, default 0 */
#define G7_TRIGGER_CFG_REMAP_HI     6u   /* output range high %, default 100 */
#define G7_TRIGGER_CFG_HAIR         12u  /* bit7 hair trigger on, bits0..6
                                          * mode (1 dynamic, 2 static);
                                          * signed >= 0 permits the curve */
#define G7_TRIGGER_CFG_CURVE_MODE   G7_TRIGGER_CFG_HAIR
#define G7_TRIGGER_CFG_HAIR_PRESS   13u  /* % travel to press, default 10 */
#define G7_TRIGGER_CFG_HAIR_RELEASE 14u  /* 100 - % travel to release, def. 90 */
#define G7_TRIGGER_CFG_CURVE_EN     15u  /* ==1 uses 5-node curve */
#define G7_TRIGGER_CFG_NODES        18u  /* 5 pairs: x_i, y_i (0..255) */

#define G7_TRIGGER_MAX              1023u

/* Calibration sources. */
#define G7_TRIG_CAL_AUTO   0u   /* learned at runtime (stock b[T+0] == 0) */
#define G7_TRIG_CAL_STOCK  1u   /* factory record EEPROM 0x1740/0x1760 */
#define G7_TRIG_CAL_OURS   2u   /* our record EEPROM 0x1F80 */

/* Stock margins (filter state h[T+28]=16, h[T+30]=144, default span
 * h[T+32]=512, init 0x1e00964). */
#define G7_TRIG_REST_MARGIN   16u
#define G7_TRIG_FULL_MARGIN   144u
#define G7_TRIG_DEFAULT_SPAN  512u
/* Minimum believable rest-full span (transformed counts); live LT/RT spans
 * are ~1900. */
#define G7_TRIG_MIN_SPAN      600u

/* Drift handling (ours, on top of stock). */
#define G7_TRIG_LIVE_MARGIN   32u    /* deadband below the tracked rest */
#define G7_TRIG_UP_MS         100u   /* released-further persistence (10 samples at 10 ms) */
#define G7_TRIG_CM_BAND       200u   /* common-mode re-zero window (50 raw) */
#define G7_TRIG_CM_MATCH      28u    /* |d1 - d2| for "same" drift (7 raw) */
#define G7_TRIG_CM_STILL      8u     /* stationary band */
#define G7_TRIG_CM_MS         2000u
/* One trigger alone, still just below its rest (2026-12-26: LT came back 18
 * raw short of its power-on rest after a full pull and stayed; RT had not
 * moved). Re-zero it after SOLO_MS within CM_STILL, if it sits no deeper
 * than SOLO_BAND below the rest and, when calibrated, no deeper than
 * SOLO_BAND below the calibrated rest (so it cannot ratchet in). */
#define G7_TRIG_SOLO_BAND     96u    /* 24 raw, ~5 % travel */
#define G7_TRIG_SOLO_MS       5000u

typedef struct {
    uint8_t  state;    /* b[2]: 1 = pressed */
    uint8_t  armed;    /* b[3] */
    uint16_t extreme;  /* h[10]: min while released / max while pressed */
} g7_trigger_hair_t;

typedef struct {
    /* calibration */
    uint16_t cal_rest, cal_full;
    uint8_t  cal_src;
    /* hysteresis filter (stock h[T+44], warm-up b[T+42]/[T+43]) */
    uint8_t  ready, warm;
    uint16_t value;
    /* live reference points actually used */
    uint16_t rest, full;
    uint8_t  up_on;          /* above the tracked rest since up_t0 */
    uint8_t  last_valid;
    uint32_t up_t0, last_ms; /* last sample not above rest; previous sample */
    /* common-mode drift detector */
    uint16_t cm_ref;
    uint32_t cm_t0;
    uint32_t rezeros;
    /* single-trigger drift detector */
    uint16_t solo_ref;
    uint32_t solo_t0;
    /* outputs */
    uint16_t lin, out;
    g7_trigger_hair_t hair;
} g7_trigger_t;

void g7_trigger_init(g7_trigger_t *t);
/* Set {rest, full} (transformed domain, rest > full). Returns 0 or -1 when
 * the pair is not believable (then the trigger stays as it was). */
int g7_trigger_set_cal(g7_trigger_t *t, uint16_t rest, uint16_t full,
                       uint8_t src);
/* Parse a stock 6-byte factory record (BE rest, BE full, a6 6a). */
int g7_trigger_parse_stock_cal(const uint8_t rec[6], uint16_t *rest,
                               uint16_t *full);

/* Stock 12-bit inverted hall transform: ((raw << 2) ^ 0xffc) & 0xffff. */
uint16_t g7_trigger_transform(uint16_t raw);

/* Stock 5-segment square-root linearisation (0x1e168e6..0x1e16b58):
 * d = (rest - full) - 144 - 16, breakpoints rest - d*k^2/25 (k = 1..4) and
 * full + 144; each segment is 1/5 of 0..1023. v >= rest -> 0. */
uint16_t g7_trigger_linearize(uint16_t rest, uint16_t full, uint16_t v);

/* Feed one transformed sample (mean of a burst) taken at now_ms; returns the
 * linearised 0..1023 travel (0 during the 8-sample warm-up). */
uint16_t g7_trigger_feed_ms(g7_trigger_t *t, uint16_t v, uint32_t now_ms);
/* Same, samples 10 ms apart (the original tick; host tests). */
uint16_t g7_trigger_feed(g7_trigger_t *t, uint16_t v);

/* Drift re-zero (call once per tick): both triggers sunk alike (common
 * mode), or one trigger still just below its rest (G7_TRIG_SOLO_*). */
void g7_trigger_common_mode(g7_trigger_t *a, g7_trigger_t *b, uint32_t now_ms);

/* Stock trigger curve (0x1e16b6e): start/end deadzones, optional 5-node
 * curve, output range remap. */
uint16_t g7_trigger_curve(const uint8_t cfg[G7_TRIGGER_CFG_LEN], uint16_t val);

/* Stock hair-trigger engine (0x1e11c3c; wrappers 0x1e11cf4/0x1e11d0a).
 * mode 1 = dynamic (press when risen `press` above the lowest point,
 * release when fallen 1023 - `release` below the highest point); mode 2 =
 * static (press at >= release, release at <= press, armed hysteresis).
 * Returns 0 or 1023. */
uint16_t g7_trigger_hair(g7_trigger_hair_t *h, uint8_t mode, uint16_t press,
                         uint16_t release, uint16_t v);
/* Descriptor -> hair thresholds as stock 0x1e590b0..0x1e590d8. */
void g7_trigger_hair_thresholds(const uint8_t cfg[G7_TRIGGER_CFG_LEN],
                                uint16_t *press, uint16_t *release);

/* Full per-tick pipeline after g7_trigger_feed(): curve, hair trigger,
 * trigger-stop override. Stores and returns t->out (0..1023). */
uint16_t g7_trigger_output(g7_trigger_t *t,
                           const uint8_t cfg[G7_TRIGGER_CFG_LEN], int endstop);

/* Our persisted trigger record (EEPROM 0x1F80, 32 bytes, CRC16 like
 * g7_lkrec): 'G','T', ver, flags(bit0 LT hair, bit1 RT hair, bit2 cal
 * valid), LE rest/full LT, LE rest/full RT, zero pad, CRC16 @30. */
#define G7_TRIGREC_ADDR     0x1F80u
#define G7_TRIGREC_SIZE     32u
#define G7_TRIGREC_VERSION  1u
#define G7_TRIGREC_F_HAIR_L 0x01u
#define G7_TRIGREC_F_HAIR_R 0x02u
#define G7_TRIGREC_F_CAL    0x04u
typedef struct {
    uint8_t  flags;
    uint16_t rest[2], full[2];
} g7_trigrec_t;
void g7_trigrec_encode(const g7_trigrec_t *r, uint8_t out[G7_TRIGREC_SIZE]);
/* 1 valid, 0 erased (all 0xFF), -1 corrupt. */
int g7_trigrec_decode(const uint8_t in[G7_TRIGREC_SIZE], g7_trigrec_t *r);

#endif /* G7_TRIGGER_H */
