#ifndef G7_MODE_H
#define G7_MODE_H

#include <stdint.h>

/* Operating mode from the rear switch, as stock v2.55 (notes/24):
 * every move into or out of the middle is a clean restart, and one boot
 * decision picks the mode.
 *   WIRED     switch in the middle: USB only, the radio never runs; off
 *             unless plugged in (power policy).
 *   CHARGE    BT/2.4G side, plugged in, not started by Home (5 V plug-in
 *             wake, or restarted by a switch move): radio off, ring dark,
 *             Home connects, unplugging turns it off.  Stock "wireless
 *             power on have charge no bt run" / "...press ps key reconnect".
 *   WIRELESS  BT/2.4G side otherwise: BT starts and connects.  Stock
 *             "wireless power on no charge start bt connect". */
enum { G7_MODE_NONE = 0, G7_MODE_WIRED, G7_MODE_CHARGE, G7_MODE_WIRELESS };

/* P3_WKUP_PND at boot: 0xff when the boot was not a wake from soft-off
 * (soft reset, flash reset); bit 1 Home (PB11), bit 2 5 V plugged (PC03).
 * Measured 2026-12-26: Home wake 0x02, plug-in wake 0x06. */
#define G7_WK_INVALID 0xffu
#define G7_WK_HOME    0x02u
#define G7_WK_5V      0x04u

/* Boot decision. pos = G7_SW_* (g7_hostsel.h), ext = 5 V present,
 * wk = wake pending at boot, from_switch = restarted for a switch move. */
unsigned g7_mode_boot(unsigned pos, int ext, uint32_t wk, int from_switch);

/* A settled move from the position last acted on to pos needs a restart
 * (into or out of the middle).  Moves between the two sides do not: the
 * BT role follows the switch at runtime. */
int g7_mode_needs_restart(unsigned acted, unsigned pos);

const char *g7_mode_name(unsigned mode);

#endif
