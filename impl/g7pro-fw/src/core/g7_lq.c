/* Link quality accounting (include/g7_lq.h, notes/28). */
#include "g7_lq.h"

/* No libc on the target build of core modules. */
static void lq_zero(void *p, unsigned n)
{
    uint8_t *b = p;
    while (n--) {
        *b++ = 0;
    }
}

unsigned g7_lq_delay_bin(uint32_t ms)
{
    return ms < 6u ? 0u : ms < 12u ? 1u : ms < 25u ? 2u : ms < 50u ? 3u :
           ms < 100u ? 4u : ms < 250u ? 5u : 6u;
}

unsigned g7_lq_rssi_bin(int dbm)
{
    return dbm >= -50 ? 0u : dbm >= -60 ? 1u : dbm >= -70 ? 2u : dbm >= -80 ? 3u :
           dbm >= -90 ? 4u : 5u;
}

void g7_lq_reset(g7_lq_t *q, uint32_t now_ms)
{
    lq_zero(q, sizeof *q);
    q->t0_ms = now_ms;
    q->rssi_min = 127;
    q->rssi_max = -128;
    q->sec_rssi_min = 127;
}

void g7_lq_scan(g7_lq_t *q, uint32_t now_ms, uint32_t buttons, uint32_t sig, int up)
{
    if (!q->have_prev) {
        q->have_prev = 1;
        q->prev_buttons = q->sent_buttons = buttons;
        q->prev_sig = sig;
        q->up = (uint8_t)(up != 0);
        return;
    }
    uint32_t ch = buttons ^ q->prev_buttons;
    if (!up) {
        /* Nothing reaches the receiver: every press is lost (it sees the
         * state again after the reconnect). */
        for (uint32_t p = ch & buttons; p; p &= p - 1u) {
            q->down_presses++;
        }
        lq_zero(q->toggles, sizeof q->toggles);
        q->sent_buttons = buttons;
        q->has_pending = 0;
        q->has_inflight = 0;
    } else {
        for (unsigned b = 0; b < 32u; b++) {
            if ((ch >> b & 1u) && q->toggles[b] < 255u) {
                q->toggles[b]++;
            }
        }
        if ((ch || sig != q->prev_sig) && !q->has_pending) {
            q->has_pending = 1;
            q->pending_since = now_ms;
        }
    }
    q->prev_buttons = buttons;
    q->prev_sig = sig;
    q->up = (uint8_t)(up != 0);
}

void g7_lq_sent(g7_lq_t *q, uint32_t now_ms)
{
    q->reports++;
    /* A report carries the latest scan.  Per button, the receiver sees at
     * most one transition (the net change); every other pair of transitions
     * since the previous report was a press + release it never saw. */
    uint32_t net = q->prev_buttons ^ q->sent_buttons;
    for (unsigned b = 0; b < 32u; b++) {
        unsigned n = q->toggles[b];
        if (n) {
            unsigned seen = (unsigned)(net >> b & 1u);
            q->lost_taps += (n - seen) / 2u;
            q->toggles[b] = 0;
        }
    }
    q->sent_buttons = q->prev_buttons;
    q->inflight_origin = q->has_pending ? q->pending_since : now_ms;
    q->has_inflight = 1;
    q->has_pending = 0;
}

void g7_lq_idle(g7_lq_t *q)
{
    q->has_pending = 0;
    lq_zero(q->toggles, sizeof q->toggles);
    q->sent_buttons = q->prev_buttons;
}

void g7_lq_done(g7_lq_t *q, uint32_t now_ms)
{
    if (!q->has_inflight) {
        return;
    }
    q->has_inflight = 0;
    uint32_t d = now_ms - q->inflight_origin;
    q->delay_hist[g7_lq_delay_bin(d)]++;
    q->delay_n++;
    if (d > q->delay_max) {
        q->delay_max = d;
    }
    if (d > q->sec_delay_max) {
        q->sec_delay_max = d;
    }
}

void g7_lq_rssi(g7_lq_t *q, int rssi_dbm)
{
    if (rssi_dbm > 127) rssi_dbm = 127;
    if (rssi_dbm < -128) rssi_dbm = -128;
    q->rssi_hist[g7_lq_rssi_bin(rssi_dbm)]++;
    q->rssi_sum += rssi_dbm;
    q->rssi_n++;
    if (rssi_dbm < q->rssi_min) q->rssi_min = (int8_t)rssi_dbm;
    if (rssi_dbm > q->rssi_max) q->rssi_max = (int8_t)rssi_dbm;
    if (rssi_dbm < q->sec_rssi_min) q->sec_rssi_min = (int8_t)rssi_dbm;
}

void g7_lq_link_down(g7_lq_t *q, uint8_t reason)
{
    q->link_downs++;
    q->last_down_reason = reason;
    q->has_inflight = 0;
}
