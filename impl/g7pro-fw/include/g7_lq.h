/* Link quality of the controller's Bluetooth link (notes/28): what an input
 * change actually waits before the radio has delivered it, quick presses the
 * receiver never saw, signal strength, and link drops.  Pure logic, host
 * tested (tests/test_lq.c); the target feeds it from the app loop and the BT
 * glue (g7_bt.c) and prints it with CDC `lq`. */
#ifndef G7_LQ_H
#define G7_LQ_H

#include <stdint.h>

#define G7_LQ_BINS 7          /* delay ms: <6 <12 <25 <50 <100 <250 >=250 */
#define G7_LQ_RSSI_BINS 6     /* dBm: >=-50 >=-60 >=-70 >=-80 >=-90 <-90 */

typedef struct {
    uint32_t t0_ms;
    /* change seen by the scan -> the radio reported the report carrying it done */
    uint32_t delay_hist[G7_LQ_BINS];
    uint32_t delay_max, delay_n;
    uint32_t reports;          /* reports handed to the radio */
    uint32_t lost_taps;        /* press+release pairs never seen by the receiver */
    uint32_t down_presses;     /* presses while the link was down */
    uint32_t link_downs;
    uint8_t last_down_reason;
    int8_t rssi_min, rssi_max;
    int32_t rssi_sum;
    uint32_t rssi_n;
    uint32_t rssi_hist[G7_LQ_RSSI_BINS];
    /* per second, for `lq mon` (the monitor clears them) */
    uint32_t sec_delay_max;
    int8_t sec_rssi_min;
    /* tracking (not printed) */
    uint32_t pending_since;    /* first unsent change */
    uint32_t inflight_origin;  /* change time carried by the report in flight */
    uint32_t prev_buttons, sent_buttons, prev_sig;
    uint8_t toggles[32];       /* per button: transitions since the last report */
    uint8_t up, have_prev, has_pending, has_inflight;
} g7_lq_t;

void g7_lq_reset(g7_lq_t *q, uint32_t now_ms);
/* Every input scan: buttons as the receiver sees them, a signature of the
 * other report contents (sticks, triggers, ...), and whether the link is up. */
void g7_lq_scan(g7_lq_t *q, uint32_t now_ms, uint32_t buttons, uint32_t sig, int up);
/* A report with the current input state was handed to the radio. */
void g7_lq_sent(g7_lq_t *q, uint32_t now_ms);
/* The link was free and no report differed: nothing pending reaches the
 * receiver (unmapped buttons, changes below report resolution). */
void g7_lq_idle(g7_lq_t *q);
/* The radio reported the report in flight done. */
void g7_lq_done(g7_lq_t *q, uint32_t now_ms);
void g7_lq_rssi(g7_lq_t *q, int rssi_dbm);
void g7_lq_link_down(g7_lq_t *q, uint8_t reason);
unsigned g7_lq_delay_bin(uint32_t ms);
unsigned g7_lq_rssi_bin(int dbm);

#endif
