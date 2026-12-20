/*
 * g7p_storage.h - on-board Pico flash store for loader + controller slot image.
 *
 * Adapted from FM-1 Transporter (MIT, Copyright (c) 2026 kurogedelic).
 * See LICENSE.
 *
 * All Pico flash erase/program operations in this module must run on core 0
 * via flash_safe_execute(); core 1 calls flash_safe_execute_core_init() once
 * before it can be locked out.  Reads use XIP and are safe on either core
 * while no Pico flash write is in progress.
 */
#ifndef G7P_STORAGE_H
#define G7P_STORAGE_H

#include <stdbool.h>
#include <stdint.h>

#include "storage_layout.h"

/* zlib-compatible CRC32 (same as Python zlib.crc32). */
uint32_t g7p_crc32(uint32_t crc, const uint8_t *data, uint32_t len);

/*
 * Core 0 only: erase a 4 KiB Pico flash sector and program it with data.
 * offset must be 4 KiB aligned, len must be 4096, data must be in RAM.
 * Returns 0 on success, negative on failure.
 */
int g7p_pico_flash_erase_write(uint32_t offset, const uint8_t *data, uint32_t len);

/* Read and validate the header from XIP.  Returns false on bad magic/CRC. */
bool g7p_storage_read_header(G7pStorageHeader *hdr);
bool g7p_storage_header_valid(const G7pStorageHeader *hdr);

/* Core 0 only: rewrite the header sector with a valid CRC. */
bool g7p_storage_write_header(G7pStorageHeader *hdr);

/*
 * Core 0 only: write one 4096-byte sector into the loader or image area.
 * area_off is PICO_STORAGE_LOADER_OFF or PICO_STORAGE_IMAGE_OFF; data_off is
 * the file-relative sector offset (4 KiB aligned); crc is CRC32 of data.
 */
bool g7p_storage_write_chunk(uint32_t area_off, uint32_t data_off, const uint8_t *data,
                             uint32_t len, uint32_t crc);

/*
 * Core 0 only: validate lengths/ranges, recompute loader and image CRCs from
 * XIP, and write the header with state PENDING.  out receives the written
 * header (including CRCs) so the host can compare them with its local files.
 */
bool g7p_storage_commit(uint32_t loader_len, uint32_t image_len, uint32_t app_addr,
                        G7pStorageHeader *out);

/* Core 0 only: update only the state field of a valid header. */
bool g7p_storage_set_state(uint16_t state);

/* Core 0 only: erase the header sector (state EMPTY / all 0xFF). */
bool g7p_storage_clear(void);

/* Convenience for core 0 status requests. */
const char *g7p_storage_state_name(uint16_t state);

#endif /* G7P_STORAGE_H */
