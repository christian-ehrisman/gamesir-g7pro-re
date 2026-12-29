/* Host tests for the link quality accounting (src/core/g7_lq.c). */
#include <stdio.h>
#include "g7_lq.h"

static int failures, checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

#define A 0x1u
#define B 0x2u

int main(void)
{
    g7_lq_t q;

    /* Free link: every change goes out in the same scan; delay = scan -> done. */
    g7_lq_reset(&q, 1000);
    g7_lq_scan(&q, 1000, 0, 0, 1);
    g7_lq_scan(&q, 1010, A, 0, 1); g7_lq_sent(&q, 1010); g7_lq_done(&q, 1013);
    g7_lq_scan(&q, 1020, 0, 0, 1); g7_lq_sent(&q, 1020); g7_lq_done(&q, 1024);
    CHECK(q.reports == 2 && q.lost_taps == 0);
    CHECK(q.delay_n == 2 && q.delay_hist[0] == 2 && q.delay_max == 4);

    /* Stalled link: A pressed and released twice and B pressed while one
     * report is in flight for 300 ms.  The next report shows B down only:
     * both A taps are lost; the delay counts from the first change. */
    g7_lq_reset(&q, 2000);
    g7_lq_scan(&q, 2000, 0, 0, 1);
    g7_lq_scan(&q, 2010, 0, 7, 1); g7_lq_sent(&q, 2010);           /* stick moved */
    g7_lq_scan(&q, 2020, A, 7, 1);
    g7_lq_scan(&q, 2030, 0, 7, 1);
    g7_lq_scan(&q, 2040, A, 7, 1);
    g7_lq_scan(&q, 2050, B, 7, 1);
    g7_lq_done(&q, 2310);                                           /* stall ends */
    CHECK(q.delay_max == 300 && q.delay_hist[6] == 1);
    g7_lq_scan(&q, 2320, B, 7, 1); g7_lq_sent(&q, 2320); g7_lq_done(&q, 2325);
    CHECK(q.lost_taps == 2);
    CHECK(q.delay_hist[g7_lq_delay_bin(2325 - 2020)] == 2);         /* from A's first press */

    /* A press that is still held is seen (one transition, net change). */
    g7_lq_reset(&q, 0);
    g7_lq_scan(&q, 0, 0, 0, 1);
    g7_lq_scan(&q, 10, A, 0, 1);
    g7_lq_scan(&q, 20, 0, 0, 1);
    g7_lq_scan(&q, 30, A, 0, 1); g7_lq_sent(&q, 30);
    CHECK(q.lost_taps == 1);                                         /* press+release lost, last press seen */

    /* Link down: presses count as lost there, not as lost taps; a done after
     * the drop is ignored. */
    g7_lq_reset(&q, 0);
    g7_lq_scan(&q, 0, 0, 0, 1);
    g7_lq_scan(&q, 10, A, 0, 1); g7_lq_sent(&q, 10);
    g7_lq_link_down(&q, 0x08);
    g7_lq_scan(&q, 20, 0, 0, 0);
    g7_lq_scan(&q, 30, B, 0, 0);
    g7_lq_scan(&q, 40, A | B, 0, 0);
    g7_lq_done(&q, 50);
    CHECK(q.link_downs == 1 && q.last_down_reason == 0x08);
    CHECK(q.down_presses == 2 && q.delay_n == 0);
    g7_lq_scan(&q, 60, A | B, 0, 1); g7_lq_sent(&q, 60);
    CHECK(q.lost_taps == 0);

    /* An unmapped button tapped while the link is free produces no report:
     * idle clears it, so it is neither a lost tap nor a delay origin. */
    g7_lq_reset(&q, 0);
    g7_lq_scan(&q, 0, 0, 0, 1);
    g7_lq_scan(&q, 10, B, 0, 1); g7_lq_idle(&q);
    g7_lq_scan(&q, 20, 0, 0, 1); g7_lq_idle(&q);
    g7_lq_scan(&q, 30, 0, 5, 1); g7_lq_sent(&q, 30); g7_lq_done(&q, 33);
    CHECK(q.lost_taps == 0 && q.delay_max == 3);

    /* RSSI bins and extremes. */
    g7_lq_reset(&q, 0);
    g7_lq_rssi(&q, -45); g7_lq_rssi(&q, -72); g7_lq_rssi(&q, -95);
    CHECK(q.rssi_hist[0] == 1 && q.rssi_hist[3] == 1 && q.rssi_hist[5] == 1);
    CHECK(q.rssi_min == -95 && q.rssi_max == -45 && q.rssi_sum == -212 && q.rssi_n == 3);
    CHECK(q.sec_rssi_min == -95);

    /* Delay bin edges. */
    CHECK(g7_lq_delay_bin(5) == 0 && g7_lq_delay_bin(6) == 1 && g7_lq_delay_bin(49) == 3 &&
          g7_lq_delay_bin(50) == 4 && g7_lq_delay_bin(250) == 6);

    printf("test_lq: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
