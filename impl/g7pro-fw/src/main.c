#include "g7_input.h"
#include "g7_hal.h"

/* Minimal bring-up skeleton: proves the cross toolchain and HAL boundary.
 * Real input scanning, transport, profiles and BT/USB drivers get added once
 * the board map is recovered from stock 2.55. */

static g7_profile_t g_profile;

int g7_main(void)
{
    g7_profile_default(&g_profile);
    g7_input_t raw;
    g7_output_t out;

    g7_hal_log("g7pro-fw skeleton alive");
    for (;;) {
        g7_hal_read_input(&raw);
        g7_map_input(&g_profile, &raw, &out);
        (void)out;
        /* transport send goes here once the HID layer is wired up */
    }
    return 0;
}
