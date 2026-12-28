/*
 * recovery.c - BR23 USB_KEY entry, ACK detection and ROM keep-alive pulses.
 *
 * Adapted from FM-1 Transporter (MIT, Copyright (c) 2026 kurogedelic).
 * See LICENSE.
 *
 * Hardware facts shaping this implementation:
 *  - Polarity A (D+ = clock, D- = data), key 0x16EF MSB-first.
 *  - BR23 ACKs by holding both lines low for about 1-2 ms, then pulls D+ up
 *    for its oscillator calibration / USB enumeration.
 *  - Known BR23 ACK timings are 3 us or 30 us half-period; 10 us is kept as a
 *    fallback. The PIO key program is scaled from clk_sys so each half-period
 *    is configurable without changing the PIO image.
 *  - After the ACK the ROM needs 1 ms pulses (host SOFs) until the PIO USB
 *    host takes over. They are left running across the handoff.
 */

#include "recovery.h"

#include <stdio.h>
#include <stdint.h>

#include "pico/stdlib.h"
#include "hardware/pio.h"
#include "hardware/clocks.h"
#include "hardware/gpio.h"
#include "hardware/sync.h"

#include "log.h"
#include "usb_key.pio.h"

#if G7P_BOARD_DEBUGPROBE
#define LED_R 2
#define LED_G 15
#define LED_B 16
#define LED_ON 1
#define RGB_PINS 1
#elif G7P_BOARD_XIAO
#define LED_R 17
#define LED_G 16
#define LED_B 25
#define LED_ON 0
#define RGB_PINS 1
#else
/* Standard Raspberry Pi Pico: onboard LED on GP25, active high. */
#define LED_R 25
#define LED_G 25
#define LED_B 25
#define LED_ON 1
#define RGB_PINS 0
#endif

#if PIN_DM == PIN_DP + 1
#define KEY_PROGRAM usb_key_pp_program
#define KEY_CONFIG usb_key_pp_program_get_default_config
#elif PIN_DM == PIN_DP + 2
#define KEY_PROGRAM usb_key_pp_gap_program
#define KEY_CONFIG usb_key_pp_gap_program_get_default_config
#else
#error "PIN_DM must be one or two pins above PIN_DP"
#endif

#define USB_KEY_WORD 0x16EFu
#define PIO_SOF_HZ 1000000
#define GAP_PROBES 6
#define GAP_PROBE_SPACING_US 25
#define ACK_PROBE_LOWS 2
#define DP_HIGH_TIMEOUT_MS 500
#define PULSE_SAMPLE_US 100
#define PULSE_LOW_SAMPLES 3 /* 300 us low = not just one 4 us pulse */
#define HANDOFF_PULSE_MS 6000
#define CAL_DONE_MIN_MS 1000
#define PACKETS_PER_MODE 24 /* words per timing burst before rotation */

typedef struct {
    uint16_t half_us;
    const char *name;
} key_mode_t;

/* Clock D+, data D-, rotated 3 -> 30 -> 10 us half-period. */
static const key_mode_t KEY_MODES[] = {
    {3, "clock D+ data D- 3 us"},
    {30, "clock D+ data D- 30 us"},
    {10, "clock D+ data D- 10 us"},
};
#define NUM_KEY_MODES (sizeof(KEY_MODES) / sizeof(KEY_MODES[0]))

static PIO pio = pio0;
static uint sm_key, sm_sof, off_key, off_sof;
static int key_mode;
static bool key_locked;
static volatile char cmd_char;
static volatile bool cmd_pending;

void rgb(bool r, bool g, bool b) {
#if RGB_PINS
    gpio_put(LED_R, LED_ON ? r : !r);
    gpio_put(LED_G, LED_ON ? g : !g);
    gpio_put(LED_B, LED_ON ? b : !b);
#else
    gpio_put(LED_R, LED_ON ? (r || g || b) : !(r || g || b));
#endif
}

static void pad_setup(uint pin, enum gpio_drive_strength ds) {
    gpio_set_drive_strength(pin, ds);
    gpio_set_slew_rate(pin, GPIO_SLEW_RATE_SLOW);
    gpio_set_pulls(pin, false, true);
}

void g7p_recovery_release_bus(void) {
    pio_sm_set_enabled(pio, sm_key, false);
    pio_sm_set_enabled(pio, sm_sof, false);

    const uint pins[] = {PIN_DP, PIN_DM};
    for (uint i = 0; i < 2; i++) {
        uint pin = pins[i];
        gpio_set_function(pin, GPIO_FUNC_SIO);
        gpio_set_dir(pin, GPIO_IN);
        gpio_put(pin, 0);
        gpio_set_outover(pin, GPIO_OVERRIDE_NORMAL);
        gpio_set_oeover(pin, GPIO_OVERRIDE_NORMAL);
        gpio_set_inover(pin, GPIO_OVERRIDE_NORMAL);
    }
}

static bool dp(void) { return gpio_get(PIN_DP); }
static bool dm(void) { return gpio_get(PIN_DM); }

static bool probe_high(uint pin) {
    gpio_set_function(pin, GPIO_FUNC_SIO);
    gpio_put(pin, 1);
    gpio_set_dir(pin, GPIO_OUT);
    busy_wait_us_32(2);
    bool v = gpio_get(pin);
    gpio_set_dir(pin, GPIO_IN);
    gpio_put(pin, 0);
    return v;
}

static float key_clkdiv(uint16_t half_us) {
    /* 20 PIO cycles/bit; bit period = 2 * half_us => PIO clk = 10 MHz / half_us.
     * At clk_sys 120 MHz this is 12 * half_us (3 -> 36, 10 -> 120, 30 -> 360). */
    return (float)clock_get_hz(clk_sys) * (float)half_us / 10000000.0f;
}

static void key_start_mode(int mode) {
    pio_sm_set_enabled(pio, sm_key, false);

    pio_sm_config c = KEY_CONFIG(off_key);
    sm_config_set_set_pins(&c, PIN_DP, PIN_DM - PIN_DP + 1);
    sm_config_set_out_pins(&c, PIN_DM, 1);
    sm_config_set_sideset_pins(&c, PIN_DP);
    sm_config_set_out_shift(&c, false, false, 32);
    sm_config_set_clkdiv(&c, key_clkdiv(KEY_MODES[mode].half_us));

    pio_sm_init(pio, sm_key, off_key, &c);

    uint32_t mask = (1u << PIN_DP) | (1u << PIN_DM);
    pio_sm_set_pins_with_mask(pio, sm_key, 0, mask);
    pio_sm_set_pindirs_with_mask(pio, sm_key, 0, mask);
    pio_sm_clear_fifos(pio, sm_key);
    pio_sm_set_enabled(pio, sm_key, true);
}

static void key_send_packet(uint16_t half_us) {
    pio_gpio_init(pio, PIN_DP);
    pio_gpio_init(pio, PIN_DM);
    pio_sm_put_blocking(pio, sm_key, (uint32_t)USB_KEY_WORD << 16);
    uint32_t packet_us = (uint32_t)(33.0f * half_us) + 5;
    sleep_us(packet_us);
}

static int gap_sense(uint data_pin, bool *alive) {
    int lows = 0;

    for (int i = 0; i < GAP_PROBES; i++) {
        sleep_us(GAP_PROBE_SPACING_US);

        if (probe_high(data_pin)) {
            *alive = true;
            lows = 0;
        } else if (*alive && ++lows >= ACK_PROBE_LOWS) {
            return 1;
        }
    }

    return 0;
}

static void pulse_start(void) {
    gpio_set_drive_strength(PIN_DP, GPIO_DRIVE_STRENGTH_8MA);
    pio_gpio_init(pio, PIN_DP);

    pio_sm_config c = sof_pulse_program_get_default_config(off_sof);
    sm_config_set_set_pins(&c, PIN_DP, 1);
    sm_config_set_clkdiv(&c, (float)clock_get_hz(clk_sys) / PIO_SOF_HZ);

    pio_sm_init(pio, sm_sof, off_sof, &c);
    pio_sm_set_pins_with_mask(pio, sm_sof, 0, 1u << PIN_DP);
    pio_sm_set_pindirs_with_mask(pio, sm_sof, 0, 1u << PIN_DP);
    pio_sm_set_enabled(pio, sm_sof, true);
}

/* Waits for the ROM's D+ pull-up after an ACK. A D- pull-up instead means the
 * two data wires are swapped. */
static bool wait_dp_high(uint32_t timeout_ms) {
    uint64_t deadline = time_us_64() + (uint64_t)timeout_ms * 1000;
    int highs = 0;
    int dm_highs = 0;

    while (time_us_64() < deadline) {
        if (dp()) {
            if (++highs >= 5) return true;
        } else {
            highs = 0;
        }

        if (dm()) {
            if (++dm_highs == 5) {
                dlog("D- pulled up instead of D+ - are D+/D- wired swapped?");
            }
        } else {
            dm_highs = 0;
        }

        sleep_us(50);
    }

    return false;
}

/* Feeds 1 ms pulses and returns, with the pulse state machine still running,
 * as soon as the host should take over. */
void g7p_recovery_pulses_only(uint32_t ms) {
    dlog("PULSE: %lu ms of 1 ms pulses for an already attached target", (unsigned long)ms);
    pulse_start();
    sleep_ms(ms);
}

static void pulse_phase(void) {
    dlog("PULSE: D+ high (ROM pull-up), sending 4 us pulses every 1 ms");
    pulse_start();

    uint64_t start = time_us_64();
    uint32_t low_samples = 0;

    for (;;) {
        sleep_us(PULSE_SAMPLE_US);
        uint64_t now = time_us_64();
        uint64_t elapsed_us = now - start;

        if (!dp()) {
            if (++low_samples == PULSE_LOW_SAMPLES) {
                if (elapsed_us >= (uint64_t)CAL_DONE_MIN_MS * 1000) {
                    dlog("PULSE: D+ released after %.1f ms - calibration done, host takes over",
                         elapsed_us / 1000.0);
                    return;
                }
                dlog("PULSE: early D+ blip at %.1f ms, ignored", elapsed_us / 1000.0);
            }
        } else {
            low_samples = 0;
        }

        if (elapsed_us >= (uint64_t)HANDOFF_PULSE_MS * 1000) {
            dlog("PULSE: %d ms of pulses, D+=%d - handing off", HANDOFF_PULSE_MS, dp());
            return;
        }
    }
}

static bool handle_console_cmd(void) {
    if (!cmd_pending) return false;
    __dmb();
    char c = cmd_char;
    cmd_pending = false;
    __dmb();

    if (c >= '1' && c < '1' + (char)NUM_KEY_MODES) {
        key_locked = true;
        key_mode = c - '1';
        dlog("KEY: timing locked to mode %c: %s (half-period %u us)", c,
             KEY_MODES[key_mode].name, KEY_MODES[key_mode].half_us);
        key_start_mode(key_mode);
        return true;
    }
    if (c == 'a' || c == 'A') {
        key_locked = false;
        key_mode = 0;
        dlog("KEY: timing auto-rotate 3/30/10 us");
        key_start_mode(key_mode);
        return true;
    }
    if (c == 'l' || c == 'L') {
        dlog("KEY: console lock keys: 1=%s 2=%s 3=%s a=auto", KEY_MODES[0].name,
             KEY_MODES[1].name, KEY_MODES[2].name);
    }
    return false;
}

void g7p_recovery_console(char c) {
    cmd_char = c;
    __dmb();
    cmd_pending = true;
    __dmb();
}

void g7p_recovery_run(void) {
    uint32_t packets = 0;
    uint32_t burst = 0;
    bool alive = false;
    bool was_alive = false;
    uint64_t start = time_us_64();
    uint64_t last_status = start;
    uint64_t last_blink = start;
    bool blink = false;

    key_locked = false;
    key_mode = 0;
    cmd_pending = false;
    key_start_mode(key_mode);
    dlog("KEY: sending 0x%04X, polarity A (D+ clock, D- data), modes 3/30/10 us. "
         "USB_KEY = 0x%04X. Reset the controller now.",
         USB_KEY_WORD, USB_KEY_WORD);

    for (;;) {
        if (handle_console_cmd()) {
            burst = 0;
            alive = false;
            was_alive = false;
        }

        const key_mode_t *m = &KEY_MODES[key_mode];
        key_send_packet(m->half_us);
        packets++;
        burst++;

        int s = gap_sense(PIN_DM, &alive);

        if (alive && !was_alive) {
            dlog("data line probe responds (listening/idle target)");
            was_alive = true;
        }

        if (s == 1) {
            g7p_recovery_release_bus();
            dlog("ACK (data line held low) after %lu packets, mode %s", (unsigned long)packets,
                 m->name);
            rgb(true, true, false);

            if (wait_dp_high(DP_HIGH_TIMEOUT_MS)) {
                pulse_phase();
                return;
            }

            dlog("no D+ pull-up within %d ms (D+=%d D-=%d) - false ACK, resuming key",
                 DP_HIGH_TIMEOUT_MS, dp(), dm());
            alive = false;
            was_alive = false;
            burst = 0;
            key_start_mode(key_mode);
            continue;
        }

        if (burst >= PACKETS_PER_MODE) {
            burst = 0;
            if (!key_locked) {
                key_mode = (key_mode + 1) % (int)NUM_KEY_MODES;
            }
            key_start_mode(key_mode);
        }

        uint64_t now = time_us_64();

        if (now - last_blink > 250000) {
            blink = !blink;
            rgb(blink, false, false);
            last_blink = now;
        }

        if (now - last_status > 2000000) {
            dlog("KEY: %lu packets, mode %s%s", (unsigned long)packets,
                 KEY_MODES[key_mode].name, key_locked ? " (locked)" : "");
            last_status = now;
        }
    }
}

void g7p_recovery_wait_for_dp_low(void) {
    dlog("REKEY: waiting for D+ low - power-cycle the controller now");
    int lows = 0;
    uint64_t last_status = time_us_64();
    bool blink = false;
    uint64_t last_blink = last_status;

    for (;;) {
        if (!dp()) {
            if (++lows >= 20) break; /* 2 ms steadily low */
        } else {
            lows = 0;
        }
        uint64_t now = time_us_64();
        if (now - last_blink > 250000) {
            blink = !blink;
            rgb(blink, false, false);
            last_blink = now;
        }
        if (now - last_status > 2000000) {
            dlog("REKEY: still waiting for D+ low (D+=%d D-=%d)", dp(), dm());
            last_status = now;
        }
        sleep_us(100);
    }
    rgb(false, false, false);
    dlog("REKEY: D+ low - starting USB_KEY keying");
}

bool g7p_recovery_target_attached(void) {
    for (int i = 0; i < 50; i++) {
        if (!dp()) return false;
        sleep_us(1000);
    }
    return true;
}

void g7p_recovery_init(void) {
#if RGB_PINS
    gpio_init(LED_R);
    gpio_set_dir(LED_R, GPIO_OUT);
    gpio_init(LED_G);
    gpio_set_dir(LED_G, GPIO_OUT);
    gpio_init(LED_B);
    gpio_set_dir(LED_B, GPIO_OUT);
#else
    gpio_init(LED_R);
    gpio_set_dir(LED_R, GPIO_OUT);
#endif
    rgb(false, false, false);

    gpio_init(PIN_DP);
    gpio_init(PIN_DM);
    pad_setup(PIN_DP, GPIO_DRIVE_STRENGTH_2MA);
    pad_setup(PIN_DM, GPIO_DRIVE_STRENGTH_2MA);

    off_key = pio_add_program(pio, &KEY_PROGRAM);
    off_sof = pio_add_program(pio, &sof_pulse_program);
    sm_key = pio_claim_unused_sm(pio, true);
    sm_sof = pio_claim_unused_sm(pio, true);
    g7p_recovery_release_bus();
}
