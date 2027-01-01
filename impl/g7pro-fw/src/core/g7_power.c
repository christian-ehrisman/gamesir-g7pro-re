/* Power policy and battery state: see include/g7_power.h. */
#include "g7_power.h"

void g7_power_init(g7_power_t *p)
{
    uint8_t *b = (uint8_t *)p;
    for (unsigned i = 0; i < sizeof(*p); i++) {
        b[i] = 0;
    }
    p->idle_off_ms = G7_PWR_IDLE_OFF_MIN_DEFAULT * 60000u;
}

int g7_power_armed(const g7_power_t *p)
{
    return p->armed;
}

void g7_power_wake_begin(g7_power_t *p, uint32_t t0, int plug)
{
    p->waking = 1;
    p->wake_seen = 0;
    p->wake_plug = plug ? 1u : 0u;
    p->wake_by = G7_PWR_WAKE_BY_NONE;
    p->wake_t0 = t0;
}

int g7_power_wake_by(const g7_power_t *p)
{
    return p->wake_by;
}

int g7_power_waking(const g7_power_t *p)
{
    return p->waking;
}

int g7_power_wake_step(g7_power_t *p, uint32_t now, int home_down)
{
    if (!p->waking) {
        return G7_PWR_WAKE_ON;
    }
    uint32_t held = now - p->wake_t0;
    if (home_down) {
        p->wake_seen = 1;
        if (held >= G7_PWR_ON_HOLD_MS) {
            p->waking = 0;
            p->wake_by = G7_PWR_WAKE_BY_HOME;
            return G7_PWR_WAKE_ON;
        }
        return G7_PWR_WAKE_HOLD;
    }
    if (p->wake_seen) {                 /* let go early */
        p->wake_by = G7_PWR_WAKE_BY_TAP;
        return G7_PWR_WAKE_OFF;
    }
    if (held >= G7_PWR_ON_SEEN_MS) {    /* never seen down */
        if (p->wake_plug) {
            p->waking = 0;
            p->wake_by = G7_PWR_WAKE_BY_PLUG;
            return G7_PWR_WAKE_ON;
        }
        p->wake_by = G7_PWR_WAKE_BY_TAP;
        return G7_PWR_WAKE_OFF;
    }
    return G7_PWR_WAKE_HOLD;
}

int g7_power_step(g7_power_t *p, uint32_t now, const g7_power_in_t *in)
{
    /* Each link state starts its own count. */
    if (!p->started || in->connected != p->was_connected) {
        p->started = 1;
        p->was_connected = in->connected;
        p->idle_t0 = now;
    }
    /* Input restarts either count: connected it is use, unconnected someone
     * is trying to use the pad (Home also pages again, notes/21). */
    if (in->activity || in->keep_on) {
        p->idle_t0 = now;
    }

    /* Home held alone: dark at G7_PWR_HOME_OFF_MS, off once let go.  Not
     * the hold that woke the pad: that one ends before any off is armed. */
    if (!in->home_down) {
        p->home_seen_up = 1;
    }
    if (in->home_only && p->home_seen_up) {
        if (!p->home_timing) {
            p->home_timing = 1;
            p->home_t0 = now;
        }
        if (!p->armed && (uint32_t)(now - p->home_t0) >= G7_PWR_HOME_OFF_MS) {
            p->armed = 1;
        }
    } else {
        p->home_timing = 0;
    }
    if (p->armed) {
        if (in->home_down) {
            p->released = 0;
        } else {
            if (!p->released) {
                p->released = 1;
                p->rel_t0 = now;
            }
            if ((uint32_t)(now - p->rel_t0) >= G7_PWR_RELEASE_MS) {
                return G7_PWR_OFF_HOME;
            }
        }
        return G7_PWR_OFF_NONE;
    }

    /* Middle position: off unless plugged in (not held up by the console:
     * its open flag can outlive the cable). Never with Home down: going off
     * then wakes the pad straight back up. */
    if (in->wired && !in->ext && !in->home_down) {
        if (!p->wired_timing) {
            p->wired_timing = 1;
            p->wired_t0 = now;
        }
        if ((uint32_t)(now - p->wired_t0) >= G7_PWR_WIRED_GRACE_MS) {
            return G7_PWR_OFF_WIRED;
        }
    } else {
        p->wired_timing = 0;
    }

    if (in->keep_on) {
        p->crit_timing = 0;
        return G7_PWR_OFF_NONE;
    }
    if (p->crit_timing && (uint32_t)(now - p->crit_t0) >= G7_BAT_CRIT_MS) {
        return G7_PWR_OFF_LOWBAT;
    }
    uint32_t idle = now - p->idle_t0;
    if (in->connected) {
        if (p->idle_off_ms && idle >= p->idle_off_ms) {
            return G7_PWR_OFF_IDLE;
        }
    } else if (idle >= G7_PWR_NOHOST_OFF_MS) {
        return G7_PWR_OFF_NOHOST;
    }
    return G7_PWR_OFF_NONE;
}

void g7_power_bat_sample(g7_power_t *p, uint32_t now, uint32_t mv, int ext)
{
    ext = ext ? 1 : 0;
    if ((uint8_t)ext != p->ext) {
        p->ext = (uint8_t)ext;
        p->mv = 0;                  /* a different source: reseed the filter */
        p->crit_timing = 0;
    }
    if (mv < G7_BAT_MIN_SANE_MV || mv > (ext ? G7_BAT_MAX_EXT_MV : G7_BAT_MAX_SANE_MV)) {
        p->bad_samples++;
        return;
    }
    p->last_mv = (uint16_t)mv;
    if (p->mv == 0u) {
        p->mv_q = mv << G7_BAT_EMA_SHIFT;
    } else {
        /* mv_q += mv - mv_q / 2^k, i.e. an EMA with weight 1/2^k. */
        p->mv_q = p->mv_q - (p->mv_q >> G7_BAT_EMA_SHIFT) + mv;
    }
    p->mv = (uint16_t)((p->mv_q + (1u << (G7_BAT_EMA_SHIFT - 1u))) >> G7_BAT_EMA_SHIFT);

    if (ext) {
        p->low = 0;
        p->crit_timing = 0;
        return;
    }
    if (p->mv <= G7_BAT_LOW_MV) {
        p->low = 1;
    } else if (p->mv >= G7_BAT_LOW_CLEAR_MV) {
        p->low = 0;
    }
    if (p->mv < G7_BAT_CRIT_MV) {
        if (!p->crit_timing) {
            p->crit_timing = 1;
            p->crit_t0 = now;
        }
    } else {
        p->crit_timing = 0;
    }
}

/* Generic 1-cell Li-ion open-circuit voltage curve (light load: the pad
 * draws a few tens of mA from 1200 mAh).  Linear between points. */
int g7_bat_percent(uint32_t mv)
{
    static const uint16_t v[] = {3400, 3680, 3740, 3770, 3790, 3820, 3870, 3920, 4000, 4100, 4180};
    static const uint8_t pc[] = {0, 10, 20, 30, 40, 50, 60, 70, 80, 90, 100};
    const unsigned n = sizeof(v) / sizeof(v[0]);
    if (mv == 0u) {
        return -1;
    }
    if (mv <= v[0]) {
        return 0;
    }
    if (mv >= v[n - 1u]) {
        return 100;
    }
    for (unsigned i = 1; i < n; i++) {
        if (mv < v[i]) {
            uint32_t span = (uint32_t)(v[i] - v[i - 1u]);
            uint32_t d = mv - v[i - 1u];
            return (int)(pc[i - 1u] + (d * (uint32_t)(pc[i] - pc[i - 1u]) + span / 2u) / span);
        }
    }
    return 100;
}

const char *g7_power_reason_name(int reason)
{
    switch (reason) {
    case G7_PWR_OFF_IDLE:   return "idle";
    case G7_PWR_OFF_NOHOST: return "no host";
    case G7_PWR_OFF_HOME:   return "Home held";
    case G7_PWR_OFF_LOWBAT: return "battery low";
    case G7_PWR_OFF_WIRED:  return "switch in the middle, unplugged";
    case G7_PWR_OFF_CMD:    return "command";
    case G7_PWR_OFF_TAP:    return "Home let go before 2 s";
    default:                return "none";
    }
}
