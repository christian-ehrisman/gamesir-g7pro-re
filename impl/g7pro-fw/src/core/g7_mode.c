/* Operating mode from the rear switch: see include/g7_mode.h, notes/24. */
#include "g7_mode.h"
#include "g7_hostsel.h"

unsigned g7_mode_boot(unsigned pos, int ext, uint32_t wk, int from_switch)
{
    if (pos == G7_SW_MIDDLE) {
        return G7_MODE_WIRED;
    }
    if (!ext) {
        return G7_MODE_WIRELESS;
    }
    if (from_switch) {
        return G7_MODE_CHARGE;
    }
    if (wk != G7_WK_INVALID && (wk & G7_WK_5V)) {
        return G7_MODE_CHARGE;
    }
    return G7_MODE_WIRELESS;
}

int g7_mode_needs_restart(unsigned acted, unsigned pos)
{
    if (pos == acted || pos == G7_SW_UNKNOWN || acted == G7_SW_UNKNOWN) {
        return 0;
    }
    return (acted == G7_SW_MIDDLE || pos == G7_SW_MIDDLE) ? 1 : 0;
}

const char *g7_mode_name(unsigned mode)
{
    switch (mode) {
    case G7_MODE_WIRED: return "wired (middle: USB only, radio off)";
    case G7_MODE_CHARGE: return "charging only (radio off; Home connects)";
    case G7_MODE_WIRELESS: return "wireless";
    default: return "none";
    }
}
