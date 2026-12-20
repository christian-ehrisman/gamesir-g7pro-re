#ifndef G7_TRIGGER_H
#define G7_TRIGGER_H

#include <stdint.h>

/* Hall-trigger pipeline recovered from stock controller v2.55
 * (notes/07-stock-firmware-re-map.md §4.4):
 *
 *   raw ADC slot 0/1 (h[0xf980+0xab8]/[0xaba])
 *     -> g7_trigger_transform()   ((raw << 2) ^ 0xffc) & 0xffff
 *     -> g7_trigger_filter_step() 8-sample history average (state 0xf980+0xffe
 *                                  for trig1, 0xf980+0xfc0 for trig2)
 *     -> filtered raw h[0xf980+0x1a2]/[0x1a4]; >= 13 clears end-stop flag
 *        b[0xf980+0x5e8]/[0x5ec]
 *     -> g7_trigger_curve(cfg, val) with cfg = profile+0xcc / +0xe8
 *     -> h[0xf980+0x18c]/[0x18e]; nonzero ORs virtual key1 bits 12/13.
 *
 * Clean-room note: the stock filter's adaptive slew/hold block (0x1e167b4
 * after the 8-sample average) uses soft-float helpers and is not yet fully
 * decoded; this implementation keeps the confirmed warm-up (first 8 calls
 * return 0) and sum>>3 ring average with the >3 change deadband for the
 * stored value. */

#define G7_TRIGGER_CFG_LEN 28u

/* Byte offsets inside the 28-byte trigger descriptor. */
#define G7_TRIGGER_CFG_ENABLE       2u   /* ==1 enables scaling/remap */
#define G7_TRIGGER_CFG_START_PCT    3u
#define G7_TRIGGER_CFG_END_PCT      4u
#define G7_TRIGGER_CFG_REMAP_LO     5u
#define G7_TRIGGER_CFG_REMAP_HI     6u
#define G7_TRIGGER_CFG_CURVE_MODE  12u   /* signed; >=0 permits 5-node curve */
#define G7_TRIGGER_CFG_CURVE_EN    15u   /* ==1 uses 5-node curve */
#define G7_TRIGGER_CFG_NODES       18u   /* 5 pairs: x_i, y_i (0..255) */

/* Filter state matching the confirmed stock fields:
 *   ready = b[state+42], count = b[state+43], hist[0..7] = h[state+46..60]
 *   (hist[0] newest), value = h[state+44] previous stored filtered value. */
typedef struct {
    uint8_t  ready;
    uint8_t  count;
    uint16_t hist[8];
    uint16_t value;
} g7_trigger_filter_t;

/* Per-trigger runtime: filter + end-stop flag (b[S+0x5e8]/[0x5ec], init 1,
 * cleared when filtered raw >= 13 or by hardware end-stop bits 29/30). */
typedef struct {
    g7_trigger_filter_t filter;
    uint8_t endstop;
} g7_trigger_t;

void g7_trigger_filter_init(g7_trigger_filter_t *st);
void g7_trigger_init(g7_trigger_t *t);

/* Stock 12-bit inverted hall transform: ((raw << 2) ^ 0xffc) & 0xffff. */
uint16_t g7_trigger_transform(uint16_t raw);

/* Stock 8-sample ring average filter (0x1e167b4 core; see note above). */
uint16_t g7_trigger_filter_step(g7_trigger_filter_t *st, uint16_t val);

/* Stock trigger curve/calibration (0x1e16b6e): start/end percentage scaling,
 * optional 5-node piecewise curve, optional lo/hi percent remap. */
uint16_t g7_trigger_curve(const uint8_t cfg[G7_TRIGGER_CFG_LEN], uint16_t val);

/* Convenience: transform raw ADC sample, filter it, update end-stop flag, and
 * return the curve output (stock h[S+0x18c]/[0x18e]). A zero return means the
 * virtual key1 bit (12/13) is not set this scan. */
uint16_t g7_trigger_process(g7_trigger_t *t, uint16_t raw_adc,
                            const uint8_t cfg[G7_TRIGGER_CFG_LEN]);

#endif /* G7_TRIGGER_H */
