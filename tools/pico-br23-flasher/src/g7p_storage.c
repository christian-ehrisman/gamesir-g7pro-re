/*
 * g7p_storage.c - on-board Pico flash store for loader + controller slot image.
 *
 * Adapted from FM-1 Transporter (MIT, Copyright (c) 2026 kurogedelic).
 * See LICENSE.
 */

#include "g7p_storage.h"

#include <string.h>

#include "pico/stdlib.h"
#include "hardware/flash.h"
#include "pico/flash.h"

#include "log.h"

/* Static RAM buffers: flash callbacks must not run from or read XIP.  Both are
 * 256-byte aligned for the RP2040 flash programming path. */
static uint8_t __attribute__((aligned(256))) sector_buf[PICO_STORAGE_SECTOR_SIZE];
static uint8_t __attribute__((aligned(256))) header_sector[PICO_STORAGE_SECTOR_SIZE];

uint32_t g7p_crc32(uint32_t crc, const uint8_t *p, uint32_t len) {
    crc = ~crc;
    while (len--) {
        crc ^= *p++;
        for (int b = 0; b < 8; b++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1)));
    }
    return ~crc;
}

typedef struct {
    uint32_t offset;
    const uint8_t *data;
    uint32_t len;
} flash_job_t;

static void __not_in_flash_func(flash_job_run)(void *param) {
    const flash_job_t *job = (const flash_job_t *)param;
    flash_range_erase(job->offset, job->len);
    flash_range_program(job->offset, job->data, job->len);
}

int g7p_pico_flash_erase_write(uint32_t offset, const uint8_t *data, uint32_t len) {
    if (!data) return -1;
    if ((offset % PICO_STORAGE_SECTOR_SIZE) || (len % PICO_STORAGE_SECTOR_SIZE) || !len) {
        return -1;
    }
    /* The updater firmware lives below the storage header; never erase or
     * program any part of the firmware region 0..0x100000. */
    if (offset < PICO_STORAGE_HEADER_OFF) return -3;
    const uint32_t flash_size = 2u * 1024u * 1024u;
    if (offset >= flash_size || len > flash_size - offset) return -2;

    flash_job_t job = {.offset = offset, .data = data, .len = len};
    int rc = flash_safe_execute(flash_job_run, &job, 5000);
    if (rc) {
        dlog("PICOFLASH: %06lX+%lu failed rc=%d", (unsigned long)offset,
             (unsigned long)len, rc);
        return rc;
    }
    return 0;
}

bool g7p_storage_header_valid(const G7pStorageHeader *hdr) {
    if (memcmp(hdr->magic, "G7PF", 4) != 0) return false;
    if (hdr->version != G7P_STORAGE_VERSION) return false;
    if (hdr->state > G7P_STATE_FAILED) return false;
    uint32_t crc = g7p_crc32(0, (const uint8_t *)hdr, G7P_STORAGE_HEADER_CRC_COVER);
    return crc == hdr->header_crc;
}

bool g7p_storage_read_header(G7pStorageHeader *hdr) {
    const void *p = (const void *)(XIP_BASE + PICO_STORAGE_HEADER_OFF);
    memcpy(hdr, p, sizeof(*hdr));
    return g7p_storage_header_valid(hdr);
}

bool g7p_storage_write_header(G7pStorageHeader *hdr) {
    if (!hdr) return false;
    memcpy(hdr->magic, "G7PF", 4);
    hdr->version = G7P_STORAGE_VERSION;
    memset(hdr->reserved, 0, sizeof(hdr->reserved));
    hdr->header_crc = 0;
    hdr->header_crc = g7p_crc32(0, (const uint8_t *)hdr, G7P_STORAGE_HEADER_CRC_COVER);

    memset(header_sector, 0xFF, sizeof(header_sector));
    memcpy(header_sector, hdr, sizeof(*hdr));
    if (g7p_pico_flash_erase_write(PICO_STORAGE_HEADER_OFF, header_sector,
                                   sizeof(header_sector)) != 0) {
        return false;
    }
    dlog("STORE: header written state=%s loader=%lu/%08lX image=%lu/%08lX",
         g7p_storage_state_name(hdr->state), (unsigned long)hdr->loader_len,
         (unsigned long)hdr->loader_crc, (unsigned long)hdr->image_len,
         (unsigned long)hdr->image_crc);
    return true;
}

bool g7p_storage_write_chunk(uint32_t area_off, uint32_t data_off, const uint8_t *data,
                             uint32_t len, uint32_t crc) {
    uint32_t area_size;
    if (area_off == PICO_STORAGE_LOADER_OFF) {
        area_size = PICO_STORAGE_LOADER_AREA_SIZE;
    } else if (area_off == PICO_STORAGE_IMAGE_OFF) {
        area_size = G7P_APP_MAX_LEN; /* also <= PICO_STORAGE_IMAGE_AREA_SIZE */
    } else {
        return false;
    }

    if (!data || len != PICO_STORAGE_SECTOR_SIZE) return false;
    if (data_off % PICO_STORAGE_SECTOR_SIZE) return false;
    if (data_off > area_size || len > area_size - data_off) return false;
    if (g7p_crc32(0, data, len) != crc) return false;

    memcpy(sector_buf, data, len);
    return g7p_pico_flash_erase_write(area_off + data_off, sector_buf, len) == 0;
}

bool g7p_storage_commit(uint32_t loader_len, uint32_t image_len, uint32_t app_addr,
                        G7pStorageHeader *out) {
    if (loader_len != G7P_BR23_LOADER_LEN) return false;
    if (loader_len > PICO_STORAGE_LOADER_AREA_SIZE) return false;
    if (image_len == 0 || image_len > G7P_APP_MAX_LEN) return false;
    if (app_addr != G7P_APP_FLASH_ADDR) return false;

    const uint8_t *loader = (const uint8_t *)(XIP_BASE + PICO_STORAGE_LOADER_OFF);
    const uint8_t *image = (const uint8_t *)(XIP_BASE + PICO_STORAGE_IMAGE_OFF);

    G7pStorageHeader hdr;
    memset(&hdr, 0, sizeof(hdr));
    memcpy(hdr.magic, "G7PF", 4);
    hdr.version = G7P_STORAGE_VERSION;
    hdr.state = G7P_STATE_PENDING;
    hdr.loader_len = loader_len;
    hdr.loader_crc = g7p_crc32(0, loader, loader_len);
    hdr.image_len = image_len;
    hdr.image_crc = g7p_crc32(0, image, image_len);
    hdr.app_addr = app_addr;

    if (!g7p_storage_write_header(&hdr)) return false;
    if (out) *out = hdr;
    return true;
}

bool g7p_storage_set_state(uint16_t state) {
    G7pStorageHeader hdr;
    if (!g7p_storage_read_header(&hdr)) return false;
    if (hdr.state == state) return true;
    hdr.state = state;
    return g7p_storage_write_header(&hdr);
}

bool g7p_storage_clear(void) {
    memset(sector_buf, 0xFF, sizeof(sector_buf));
    return g7p_pico_flash_erase_write(PICO_STORAGE_HEADER_OFF, sector_buf,
                                      sizeof(sector_buf)) == 0;
}

const char *g7p_storage_state_name(uint16_t state) {
    switch (state) {
    case G7P_STATE_EMPTY: return "EMPTY";
    case G7P_STATE_PENDING: return "PENDING";
    case G7P_STATE_DONE: return "DONE";
    case G7P_STATE_FAILED: return "FAILED";
    default: return "INVALID";
    }
}
