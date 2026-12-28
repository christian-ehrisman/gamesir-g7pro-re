/*
 * recovery.h - BR23 USB_KEY entry and ROM keep-alive pulses.
 *
 * Adapted from FM-1 Transporter (MIT, Copyright (c) 2026 kurogedelic).
 * See LICENSE.
 */
#ifndef G7P_RECOVERY_H
#define G7P_RECOVERY_H

#include <stdbool.h>
#include <stdint.h>

#define G7P_REKEY_MAGIC 0x4B455931u /* "KEY1" in watchdog scratch 0 */

#if G7P_BOARD_DEBUGPROBE
/* Raspberry Pi Debug Probe, UART connector: GP4 = D+, GP6 = D-. */
#define PIN_DP 4
#define PIN_DM 6
#elif G7P_BOARD_XIAO
/* Seeed XIAO RP2040: GP0/D6 = D+, GP1/D7 = D-. */
#define PIN_DP 0
#define PIN_DM 1
#else
/* Raspberry Pi Pico USB-A adapter: GP0 = D+, GP1 = D-. */
#define PIN_DP 0
#define PIN_DM 1
#endif

/* Claims PIO0 state machines and leaves the target bus released. */
void g7p_recovery_init(void);

/* True if something already pulls D+ up at boot: a running application, a
 * stale image, or a ROM UBOOT left waiting. */
bool g7p_recovery_target_attached(void);

/* Waits until D+ is steadily low (controller reset/power-cycle). Used in
 * forced-key mode so a stale image holding D+ high cannot look like an ACK. */
void g7p_recovery_wait_for_dp_low(void);

/* Sends the BR23 USB_KEY (0x16EF) at the rotated 3/30/10 us timings until the
 * ROM acknowledges with data-line low, waits for D+ high, then feeds 1 ms
 * calibration pulses. Returns with pulses STILL RUNNING: the ROM gives up if
 * they stop before the PIO USB host takes over. */
void g7p_recovery_run(void);

/* Stops every PIO0 state machine and returns GP0/GP1 to SIO inputs. Must be
 * called immediately before the PIO USB host takes the pins. */
void g7p_recovery_release_bus(void);

/* Optional timing-mode lock from the console (safe to call from core 0):
 * '1' = 3 us, '2' = 30 us, '3' = 10 us, 'a' = rotate all modes. */
void g7p_recovery_console(char c);

/* Feeds the 1 ms SOF pulses for ms without keying, then returns with them
 * still running. Used on the host-first path when D+ is already pulled up. */
void g7p_recovery_pulses_only(uint32_t ms);

void rgb(bool r, bool g, bool b);

#endif /* G7P_RECOVERY_H */
