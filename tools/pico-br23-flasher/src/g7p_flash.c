/*
 * g7p_flash.c - standalone auto-flash of the stored slot image into the G7 Pro.
 *
 * Adapted from FM-1 Transporter (MIT, Copyright (c) 2026 kurogedelic).
 * See LICENSE.
 */

#include "g7p_flash.h"

#include <string.h>

#include "pico/stdlib.h"
#include "hardware/flash.h"
#include "hardware/sync.h"

#include "jieli_uboot.h"
#include "g7p_storage.h"
#include "log.h"
#include "pio_host.h"
#include "storage_layout.h"

g7p_progress_t g7p_progress;
volatile uint8_t g7p_flash_result;

static bool auto_flash_started;
static volatile bool flash_locked;
static volatile bool core1_finished;
static uint8_t __attribute__((aligned(4))) sector_buf[PICO_STORAGE_SECTOR_SIZE];

bool g7p_flash_locked(void) {
    return flash_locked;
}

bool g7p_flash_core1_finished(void) {
    return core1_finished;
}

static void flash_fail(uint16_t code, const char *why) {
    g7p_progress.error = code;
    g7p_progress.phase = G7P_PHASE_FAILED;
    __dmb();
    g7p_flash_result = 2;
    __dmb();
    /* Do not set core1_finished: core 1 keeps servicing the PIO host and the
     * protocol so info/sflash can reuse the still-mounted UBOOT or loader.
     * g7p_auto_flash_poll() will not restart because auto_flash_started is
     * already true. */
    dlog("AUTO FLASH: FAILED (%u) %s", (unsigned)code, why);
}

const char *g7p_phase_name(uint8_t phase) {
    switch (phase) {
    case G7P_PHASE_IDLE: return "IDLE";
    case G7P_PHASE_WAIT_KEY: return "WAIT_KEY";
    case G7P_PHASE_WAIT_UBOOT: return "WAIT_UBOOT";
    case G7P_PHASE_LOADER: return "LOADER";
    case G7P_PHASE_INFO: return "INFO";
    case G7P_PHASE_FLASH: return "FLASH";
    case G7P_PHASE_RUN_APP: return "RUN_APP";
    case G7P_PHASE_DONE: return "DONE";
    case G7P_PHASE_FAILED: return "FAILED";
    default: return "?";
    }
}

static bool verify_header(const G7pStorageHeader *hdr) {
    if (!g7p_storage_header_valid(hdr)) return false;
    if (hdr->state != G7P_STATE_PENDING) return false;
    if (hdr->app_addr != G7P_APP_FLASH_ADDR) return false;
    if (hdr->loader_len != G7P_BR23_LOADER_LEN) return false;
    if (hdr->loader_crc != G7P_BR23_LOADER_CRC32) {
        dlog("AUTO FLASH: stored loader CRC %08lX != expected %08lX",
             (unsigned long)hdr->loader_crc, (unsigned long)G7P_BR23_LOADER_CRC32);
        return false;
    }
    if (hdr->image_len == 0 || hdr->image_len > G7P_APP_MAX_LEN) return false;

    const uint8_t *loader = (const uint8_t *)(XIP_BASE + PICO_STORAGE_LOADER_OFF);
    const uint8_t *image = (const uint8_t *)(XIP_BASE + PICO_STORAGE_IMAGE_OFF);
    uint32_t lcrc = g7p_crc32(0, loader, hdr->loader_len);
    uint32_t icrc = g7p_crc32(0, image, hdr->image_len);
    if (lcrc != hdr->loader_crc) {
        dlog("AUTO FLASH: loader CRC mismatch stored %08lX computed %08lX",
             (unsigned long)hdr->loader_crc, (unsigned long)lcrc);
        return false;
    }
    if (icrc != hdr->image_crc) {
        dlog("AUTO FLASH: image CRC mismatch stored %08lX computed %08lX",
             (unsigned long)hdr->image_crc, (unsigned long)icrc);
        return false;
    }
    return true;
}

static void auto_flash_run(const G7pStorageHeader *hdr) {
    /* 1. Load br23loader.bin from Pico XIP into the RAM loader buffer. */
    g7p_progress.phase = G7P_PHASE_LOADER;
    const uint8_t *loader = (const uint8_t *)(XIP_BASE + PICO_STORAGE_LOADER_OFF);
    for (uint32_t off = 0; off < hdr->loader_len; off += PICO_STORAGE_SECTOR_SIZE) {
        uint32_t n = hdr->loader_len - off;
        if (n > PICO_STORAGE_SECTOR_SIZE) n = PICO_STORAGE_SECTOR_SIZE;
        if (!jl_loader_load(off, &loader[off], n)) {
            flash_fail(1, "loader buffer load failed");
            return;
        }
    }
    dlog("AUTO FLASH: uploading br23loader.bin (%lu bytes, crc32 %08lX)",
         (unsigned long)hdr->loader_len, (unsigned long)hdr->loader_crc);
    if (!jl_ensure_loader()) {
        flash_fail(2, "loader upload failed");
        return;
    }

    /* 2. Verify this is the expected BR23 / SPI0 NOR / 1 MiB flash. */
    g7p_progress.phase = G7P_PHASE_INFO;
    jl_info_t info;
    if (!jl_info(&info)) {
        flash_fail(3, "info query failed");
        return;
    }
    dlog("AUTO FLASH: chip key %04X type %u flash id %06lX", info.chip_key, info.dev_type,
         (unsigned long)info.flash_id);
    if (info.chip_key != G7P_BR23_CHIP_KEY || info.dev_type != G7P_BR23_DEV_TYPE ||
        info.flash_id != G7P_BR23_FLASH_ID) {
        flash_fail(4, "unexpected BR23 identity");
        return;
    }

    /* 3. Erase/write/read-back verify each 4 KiB slot-B sector. */
    g7p_progress.phase = G7P_PHASE_FLASH;
    uint32_t total = (hdr->image_len + PICO_STORAGE_SECTOR_SIZE - 1) /
                     PICO_STORAGE_SECTOR_SIZE;
    if (total * PICO_STORAGE_SECTOR_SIZE > G7P_APP_MAX_LEN) {
        flash_fail(5, "image exceeds slot B");
        return;
    }
    g7p_progress.total_sectors = total;
    g7p_progress.done_sectors = 0;
    g7p_progress.current_addr = hdr->app_addr;

    const uint8_t *image = (const uint8_t *)(XIP_BASE + PICO_STORAGE_IMAGE_OFF);
    for (uint32_t i = 0; i < total; i++) {
        uint32_t off = i * PICO_STORAGE_SECTOR_SIZE;
        uint32_t n = hdr->image_len - off;
        if (n > PICO_STORAGE_SECTOR_SIZE) n = PICO_STORAGE_SECTOR_SIZE;

        memset(sector_buf, 0xFF, sizeof(sector_buf));
        memcpy(sector_buf, &image[off], n);

        uint32_t addr = hdr->app_addr + off;
        g7p_progress.current_addr = addr;
        dlog("FLASH: sector %lu/%lu @ %06lX (%lu bytes)", (unsigned long)(i + 1),
             (unsigned long)total, (unsigned long)addr, (unsigned long)n);
        jl_keepalive();
        if (!jl_flash_write_sector(addr, sector_buf)) {
            flash_fail(6, "slot write/verify failed");
            return;
        }
        g7p_progress.done_sectors = i + 1;
    }

    /* 4. Boot the freshly written application. */
    g7p_progress.phase = G7P_PHASE_RUN_APP;
    dlog("AUTO FLASH: slot verified, running application");
    jl_run_app();
    g7p_progress.phase = G7P_PHASE_DONE;
    __dmb();
    g7p_flash_result = 1;
    __dmb();
    core1_finished = true;
    dlog("AUTO FLASH: DONE; controller should re-enumerate as G7 Pro Stage-2");
}

void g7p_auto_flash_poll(void) {
    if (auto_flash_started) return;

    G7pStorageHeader hdr;
    if (!g7p_storage_read_header(&hdr) || hdr.state != G7P_STATE_PENDING) return;

    if (!g7p_host_uboot_ready()) {
        if (g7p_progress.phase == G7P_PHASE_IDLE ||
            g7p_progress.phase == G7P_PHASE_WAIT_KEY) {
            g7p_progress.phase = G7P_PHASE_WAIT_UBOOT;
        }
        return;
    }

    auto_flash_started = true;
    flash_locked = true;
    __dmb();
    g7p_progress.phase = G7P_PHASE_WAIT_UBOOT;
    g7p_progress.error = 0;
    g7p_progress.done_sectors = 0;
    g7p_progress.total_sectors = 0;
    dlog("AUTO FLASH: UBOOT ready, PENDING image found (image %lu bytes @ %06lX)",
         (unsigned long)hdr.image_len, (unsigned long)hdr.app_addr);
    if (!verify_header(&hdr)) {
        flash_fail(7, "stored header/CRC invalid");
        return;
    }
    auto_flash_run(&hdr);
}

void g7p_flash_apply_result(void) {
    uint8_t r = g7p_flash_result;
    if (!r) return;
    __dmb();
    uint16_t state = (r == 1) ? G7P_STATE_DONE : G7P_STATE_FAILED;
    if (g7p_storage_set_state(state)) {
        __dmb();
        g7p_flash_result = 0;
        __dmb();
        /* The sequence has ended and its result is persisted; allow storage
         * commands again (sflash can retry a FAILED image, or the user can
         * clear/restage a DONE one without rebooting the Pico). */
        flash_locked = false;
        dlog("STORE: header marked %s", g7p_storage_state_name(state));
    }
}
