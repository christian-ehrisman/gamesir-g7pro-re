#include <stdio.h>
#include "g7_hostsel.h"
#include "g7_lkrec.h"

static int checks, failed;
#define CHECK(c) do { checks++; if (!(c)) { failed++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

static int feed(g7_modesw_t *s, int raw, unsigned times)
{
    int changes = 0;
    for (unsigned i = 0; i < times; i++) {
        changes += g7_modesw_step(s, raw);
    }
    return changes;
}

int main(void)
{
    /* Measured levels (2026-12-23) classify cleanly with no history. */
    CHECK(g7_modesw_classify(0, G7_SW_UNKNOWN) == G7_SW_DONGLE);
    CHECK(g7_modesw_classify(508, G7_SW_UNKNOWN) == G7_SW_MIDDLE);
    CHECK(g7_modesw_classify(1017, G7_SW_UNKNOWN) == G7_SW_BT);
    CHECK(g7_modesw_classify(-1, G7_SW_BT) == G7_SW_BT);

    /* Hysteresis around both thresholds. */
    CHECK(g7_modesw_classify(G7_SW_TH_LO + 10, G7_SW_DONGLE) == G7_SW_DONGLE);
    CHECK(g7_modesw_classify(G7_SW_TH_LO + G7_SW_HYST, G7_SW_DONGLE) == G7_SW_MIDDLE);
    CHECK(g7_modesw_classify(G7_SW_TH_LO - 10, G7_SW_MIDDLE) == G7_SW_MIDDLE);
    CHECK(g7_modesw_classify(G7_SW_TH_LO - G7_SW_HYST - 1, G7_SW_MIDDLE) == G7_SW_DONGLE);
    CHECK(g7_modesw_classify(G7_SW_TH_HI + 10, G7_SW_MIDDLE) == G7_SW_MIDDLE);
    CHECK(g7_modesw_classify(G7_SW_TH_HI - 10, G7_SW_BT) == G7_SW_BT);
    CHECK(g7_modesw_classify(1017, G7_SW_MIDDLE) == G7_SW_BT);
    CHECK(g7_modesw_classify(0, G7_SW_BT) == G7_SW_DONGLE);

    /* Debounce: first known position after STABLE samples, reported once. */
    g7_modesw_t s;
    g7_modesw_init(&s);
    CHECK(s.pos == G7_SW_UNKNOWN);
    CHECK(feed(&s, 508, G7_SW_STABLE - 1) == 0 && s.pos == G7_SW_UNKNOWN);
    CHECK(feed(&s, 508, 1) == 1 && s.pos == G7_SW_MIDDLE);
    CHECK(feed(&s, 509, 20) == 0);

    /* A single-sample glitch (or a slide passing through middle) does not count. */
    CHECK(feed(&s, 0, 1) == 0 && feed(&s, 508, 5) == 0 && s.pos == G7_SW_MIDDLE);
    /* Sliding middle -> BT. */
    CHECK(feed(&s, 1017, G7_SW_STABLE) == 1 && s.pos == G7_SW_BT);
    /* BT -> dongle passing through middle for 2 samples: one change, to dongle. */
    CHECK(feed(&s, 508, 2) + feed(&s, 0, G7_SW_STABLE) == 1 && s.pos == G7_SW_DONGLE);
    /* ADC timeouts are ignored and do not reset the count. */
    CHECK(feed(&s, -1, 10) == 0 && s.pos == G7_SW_DONGLE);

    /* Roles. */
    CHECK(g7_modesw_role(G7_SW_DONGLE) == G7_LKREC_ROLE_DONGLE);
    CHECK(g7_modesw_role(G7_SW_MIDDLE) == G7_LKREC_ROLE_HOST);
    CHECK(g7_modesw_role(G7_SW_BT) == G7_LKREC_ROLE_HOST);
    CHECK(g7_modesw_role(G7_SW_UNKNOWN) == G7_LKREC_ROLE_HOST);

    /* Host pick: newest of the wanted role, unused slots ignored. */
    uint8_t used[4] = {1, 1, 0, 1};
    uint8_t role[4] = {G7_LKREC_ROLE_HOST, G7_LKREC_ROLE_DONGLE, G7_LKREC_ROLE_DONGLE,
                       G7_LKREC_ROLE_HOST};
    uint32_t seq[4] = {5, 3, 9, 7};
    CHECK(g7_hostsel_pick(used, role, seq, 4, G7_LKREC_ROLE_HOST) == 3);
    CHECK(g7_hostsel_pick(used, role, seq, 4, G7_LKREC_ROLE_DONGLE) == 1);
    used[1] = 0;
    CHECK(g7_hostsel_pick(used, role, seq, 4, G7_LKREC_ROLE_DONGLE) == -1);

    printf("test_hostsel: %d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
