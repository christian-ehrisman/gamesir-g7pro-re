#include <stdio.h>
#include "g7_mode.h"
#include "g7_hostsel.h"

static int checks, failed;
#define CHECK(c) do { checks++; if (!(c)) { failed++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

int main(void)
{
    const unsigned sides[2] = {G7_SW_DONGLE, G7_SW_BT};

    /* Middle: wired whatever else (unplugged = off is the power policy's). */
    for (int ext = 0; ext < 2; ext++)
        for (int fs = 0; fs < 2; fs++) {
            CHECK(g7_mode_boot(G7_SW_MIDDLE, ext, G7_WK_INVALID, fs) == G7_MODE_WIRED);
            CHECK(g7_mode_boot(G7_SW_MIDDLE, ext, G7_WK_5V | G7_WK_HOME, fs) == G7_MODE_WIRED);
        }

    for (int i = 0; i < 2; i++) {
        unsigned s = sides[i];
        /* On battery: always connect (stock "no charge start bt connect"). */
        CHECK(g7_mode_boot(s, 0, G7_WK_INVALID, 0) == G7_MODE_WIRELESS);
        CHECK(g7_mode_boot(s, 0, G7_WK_INVALID, 1) == G7_MODE_WIRELESS);
        CHECK(g7_mode_boot(s, 0, G7_WK_HOME, 0) == G7_MODE_WIRELESS);
        /* Plugged in, restarted for a switch move (left the middle): charge. */
        CHECK(g7_mode_boot(s, 1, G7_WK_INVALID, 1) == G7_MODE_CHARGE);
        /* Plug-in wake (measured 0x06: 5 V + a Home bit): charge. */
        CHECK(g7_mode_boot(s, 1, 0x06u, 0) == G7_MODE_CHARGE);
        CHECK(g7_mode_boot(s, 1, G7_WK_5V, 0) == G7_MODE_CHARGE);
        /* Home wake with the cable in (no 5 V edge): connect. */
        CHECK(g7_mode_boot(s, 1, G7_WK_HOME, 0) == G7_MODE_WIRELESS);
        /* Soft reset / flash reset / console reset with the cable in: connect
         * (keeps the dev loop: after a flash BT comes back by itself). */
        CHECK(g7_mode_boot(s, 1, G7_WK_INVALID, 0) == G7_MODE_WIRELESS);
        CHECK(g7_mode_boot(s, 1, 0x00u, 0) == G7_MODE_WIRELESS);
    }
    CHECK(g7_mode_boot(G7_SW_UNKNOWN, 1, G7_WK_INVALID, 0) == G7_MODE_WIRELESS);

    /* Restart only for moves into or out of the middle. */
    CHECK(g7_mode_needs_restart(G7_SW_DONGLE, G7_SW_MIDDLE) == 1);
    CHECK(g7_mode_needs_restart(G7_SW_BT, G7_SW_MIDDLE) == 1);
    CHECK(g7_mode_needs_restart(G7_SW_MIDDLE, G7_SW_DONGLE) == 1);
    CHECK(g7_mode_needs_restart(G7_SW_MIDDLE, G7_SW_BT) == 1);
    CHECK(g7_mode_needs_restart(G7_SW_DONGLE, G7_SW_BT) == 0);
    CHECK(g7_mode_needs_restart(G7_SW_BT, G7_SW_DONGLE) == 0);
    CHECK(g7_mode_needs_restart(G7_SW_MIDDLE, G7_SW_MIDDLE) == 0);
    CHECK(g7_mode_needs_restart(G7_SW_UNKNOWN, G7_SW_MIDDLE) == 0);
    CHECK(g7_mode_needs_restart(G7_SW_MIDDLE, G7_SW_UNKNOWN) == 0);

    CHECK(g7_mode_name(G7_MODE_CHARGE)[0] == 'c');
    CHECK(g7_mode_name(99)[0] == 'n');

    printf("test_mode: %d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
