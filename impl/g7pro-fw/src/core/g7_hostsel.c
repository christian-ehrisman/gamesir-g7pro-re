#include "g7_hostsel.h"
#include "g7_lkrec.h"

void g7_modesw_init(g7_modesw_t *s)
{
    s->pos = G7_SW_UNKNOWN;
    s->cand = G7_SW_UNKNOWN;
    s->n = 0;
    s->raw = -1;
}

static unsigned zone(int raw)
{
    if (raw < G7_SW_TH_LO) {
        return G7_SW_DONGLE;
    }
    return raw < G7_SW_TH_HI ? G7_SW_MIDDLE : G7_SW_BT;
}

unsigned g7_modesw_classify(int raw, unsigned prev)
{
    if (raw < 0) {
        return prev;
    }
    unsigned z = zone(raw);
    if (prev > G7_SW_BT || z == prev) {
        return z;
    }
    /* Leaving prev: require the sample to be past the shared threshold by
     * G7_SW_HYST (zones two apart are always far enough). */
    if (prev == G7_SW_DONGLE && z == G7_SW_MIDDLE && raw < G7_SW_TH_LO + G7_SW_HYST) {
        return prev;
    }
    if (prev == G7_SW_MIDDLE && z == G7_SW_DONGLE && raw > G7_SW_TH_LO - G7_SW_HYST) {
        return prev;
    }
    if (prev == G7_SW_MIDDLE && z == G7_SW_BT && raw < G7_SW_TH_HI + G7_SW_HYST) {
        return prev;
    }
    if (prev == G7_SW_BT && z == G7_SW_MIDDLE && raw > G7_SW_TH_HI - G7_SW_HYST) {
        return prev;
    }
    return z;
}

int g7_modesw_step(g7_modesw_t *s, int raw)
{
    s->raw = (int16_t)raw;
    if (raw < 0) {
        return 0;
    }
    unsigned c = g7_modesw_classify(raw, s->pos);
    if (c == s->pos) {
        s->cand = (uint8_t)c;
        s->n = 0;
        return 0;
    }
    if (c != s->cand) {
        s->cand = (uint8_t)c;
        s->n = 1;
    } else if (s->n < 255u) {
        s->n++;
    }
    if (s->n >= G7_SW_STABLE) {
        s->pos = (uint8_t)c;
        s->n = 0;
        return 1;
    }
    return 0;
}

uint8_t g7_modesw_role(unsigned pos)
{
    return pos == G7_SW_DONGLE ? G7_LKREC_ROLE_DONGLE : G7_LKREC_ROLE_HOST;
}

const char *g7_modesw_name(unsigned pos)
{
    switch (pos) {
    case G7_SW_DONGLE: return "dongle";
    case G7_SW_MIDDLE: return "middle";
    case G7_SW_BT:     return "bt";
    default:           return "unknown";
    }
}

int g7_hostsel_pick(const uint8_t *used, const uint8_t *role, const uint32_t *seq,
                    unsigned n, uint8_t want)
{
    int best = -1;
    for (unsigned i = 0; i < n; i++) {
        if (!used[i] || role[i] != want) {
            continue;
        }
        if (best < 0 || seq[i] > seq[best]) {
            best = (int)i;
        }
    }
    return best;
}
