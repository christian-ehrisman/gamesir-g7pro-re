/*
 * G7 Pro BR23 standalone/inline flasher - USB_KEY recovery + PIO USB host +
 * on-board image store.
 *
 * Adapted from FM-1 Transporter (MIT, Copyright (c) 2026 kurogedelic).
 * See LICENSE.
 *
 * Wiring (standard Raspberry Pi Pico USB-A adapter):
 *   GP0 -> D+, GP1 -> D-, VBUS -> VBUS, GND -> GND.
 *
 * core 0: native USB device (PC-facing CDC console + data channel), Pico
 *         flash storage writes (flash_safe_execute), status polling.
 * core 1: USB_KEY recovery on PIO0 -> handoff -> Pico-PIO-USB host on PIO1 ->
 *         BR23 UBOOT -> auto-flash of the stored slot image.
 */

#include <stdio.h>

#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "pico/flash.h"
#include "hardware/clocks.h"
#include "hardware/watchdog.h"
#include "tusb.h"

#include "g7p_flash.h"
#include "g7p_storage.h"
#include "jieli_uboot.h"
#include "log.h"
#include "pio_host.h"
#include "recovery.h"
#include "storage_layout.h"
#include "transporter_proto.h"

#define ATTACHED_PULSE_MS 6000

/* Reboots the flasher into forced USB_KEY mode: wait for D+ low (controller
 * power-cycle/reset), then key continuously. */
void g7p_rekey(void) {
    watchdog_hw->scratch[0] = G7P_REKEY_MAGIC;
    watchdog_reboot(0, 0, 80);
}

static void core1_main(void) {
    /* Allow core 0 to halt us around Pico flash erase/program. */
    flash_safe_execute_core_init();

    printf("\nG7 Pro BR23 flasher (standalone USB_KEY + PIO host + on-board store)\n");
    printf("Pico USB-A adapter: D+=GP0 D-=GP1, PIO host on PIO1. Do not cross-flash.\n");

    G7pStorageHeader hdr;
    bool pending = g7p_storage_read_header(&hdr) && hdr.state == G7P_STATE_PENDING;
    if (pending) {
        dlog("STORE: PENDING image %lu bytes @ %06lX loader %lu bytes",
             (unsigned long)hdr.image_len, (unsigned long)hdr.app_addr,
             (unsigned long)hdr.loader_len);
        g7p_progress.phase = G7P_PHASE_WAIT_KEY;
    }

    g7p_recovery_init();

#if G7P_HOST_ONLY
    dlog("HOST-ONLY build: skipping USB_KEY recovery");
    bool host_first = true;
#else
    bool force_key = watchdog_hw->scratch[0] == G7P_REKEY_MAGIC;
    watchdog_hw->scratch[0] = 0;
    bool host_first = false;

    if (force_key) {
        dlog("REKEY: forced USB_KEY mode");
        g7p_recovery_wait_for_dp_low();
        g7p_recovery_run();
    } else if (g7p_recovery_target_attached()) {
        host_first = true;
        dlog("D+ already pulled up - host-first (no USB_KEY); expecting BR23 UBOOT or "
             "rebooting into forced KEY if wrong");
        g7p_recovery_pulses_only(ATTACHED_PULSE_MS);
    } else {
        g7p_recovery_run();
    }
    if (pending && host_first) g7p_progress.phase = G7P_PHASE_WAIT_UBOOT;
#endif

    /* The ROM is holding D+ up and our pulses are still running. Swap owners
     * with the smallest possible gap. */
    uint64_t t_release = time_us_64();
    g7p_recovery_release_bus();
    g7p_pio_host_start(host_first);
    uint64_t t_host = time_us_64();

    rgb(true, true, true);
    dlog("HANDOFF: recovery released, PIO host started in %llu us",
         (unsigned long long)(t_host - t_release));

    for (;;) {
        if (g7p_flash_core1_finished()) {
            /* Stop servicing the PIO USB host after a successful RUN_APP: the
             * controller has re-enumerated as the new firmware, and TinyUSB
             * host would see a "wrong device" and reboot the Pico for rekey
             * before core 0 records DONE. On failure core 1 keeps running so
             * protocol diagnostics (info) and a later sflash can use the still
             * mounted UBOOT/loader without a controller power-cycle. Keep
             * interrupts enabled so flash_safe_execute can lock core 1 out
             * while core 0 writes the storage header. */
            printf("\nCORE1: auto-flash succeeded; host loop parked.\n");
            for (;;) tight_loop_contents();
        }
        g7p_pio_host_task();
        g7p_auto_flash_poll();
    }
}

/* Console (CDC 0): one-letter commands. Timing lock digits 1/2/3/a are safe
 * to route to core 1's recovery loop; the rest are host diagnostics. */
static void console_rx(const char *buf, uint32_t n) {
    static char line[8];
    static uint32_t len;
    for (uint32_t i = 0; i < n; i++) {
        char c = buf[i];
        if (c == '\r' || c == '\n') {
            if (len == 1) {
                char cmd = line[0];
                if (cmd == '1' || cmd == '2' || cmd == '3' || cmd == 'a' || cmd == 'A' ||
                    cmd == 'l' || cmd == 'L') {
                    g7p_recovery_console(cmd);
                } else {
                    g7p_pio_host_command(cmd);
                }
            } else if (len > 1) {
                g7p_pio_host_command('?');
            }
            len = 0;
        } else if (len < sizeof(line)) {
            line[len++] = c;
        }
    }
}

void tud_cdc_rx_cb(uint8_t itf) {
    char buf[64];
    uint32_t n = tud_cdc_n_read(itf, buf, sizeof(buf));
    if (itf == 0) {
        console_rx(buf, n);
    } else {
        g7p_proto_rx(buf, n);
    }
}

int main(void) {
    /* Pico-PIO-USB needs clk_sys to be a multiple of 12 MHz. The recovery
     * PIO dividers are derived from clk_sys (3/30/10 us => 36/360/120). */
    set_sys_clock_khz(120000, true);

    log_init();
    tud_init(0);

    multicore_launch_core1(core1_main);

    for (;;) {
        tud_task();
        log_drain();
        g7p_proto_core0_poll();
        g7p_proto_drain();
        g7p_flash_apply_result();
    }
}
