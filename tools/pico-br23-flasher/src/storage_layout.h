/*
 * storage_layout.h - Pico raw flash layout used by the standalone G7 Pro flasher.
 *
 * Adapted from FM-1 Transporter (MIT, Copyright (c) 2026 kurogedelic).
 * See LICENSE.
 *
 * Standard Raspberry Pi Pico: 2 MiB QSPI flash.  The updater firmware occupies
 * the first MiB; the last MiB is a raw on-board store:
 *
 *   0x100000  header sector (4 KiB, G7pStorageHeader at offset 0)
 *   0x101000  br23loader.bin area, 16 KiB
 *   0x105000  controller slot-B image area, 0xFB000 bytes (1,028,096 B)
 *
 * The controller side is intentionally restricted to slot B at SPI 0x86000
 * ([0x86000, 0xFC000), 118 x 4 KiB sectors).  Boot chain, VM (0xFC000),
 * BTIF (0xFE000) and key_mac (0xFF000) are never touched.
 */
#ifndef G7P_STORAGE_LAYOUT_H
#define G7P_STORAGE_LAYOUT_H

#include <stdint.h>

#define PICO_STORAGE_SECTOR_SIZE 0x1000u

#define PICO_STORAGE_HEADER_OFF 0x00100000u
#define PICO_STORAGE_LOADER_OFF 0x00101000u
#define PICO_STORAGE_LOADER_AREA_SIZE 0x00004000u
#define PICO_STORAGE_IMAGE_OFF 0x00105000u
#define PICO_STORAGE_IMAGE_AREA_SIZE 0x000fb000u

/* Controller SPI NOR offsets this updater is allowed to erase/write. */
#define G7P_APP_FLASH_ADDR 0x00086000u
#define G7P_APP_MAX_LEN 0x00076000u /* 0x86000 .. 0xFC000 = 118 sectors */
#define G7P_BR23_LOADER_LEN 0x00002c00u /* br23loader.bin, 11,264 B */
#define G7P_BR23_LOADER_CRC32 0x46f061e8u /* zlib CRC32 of br23loader.bin */
#define G7P_BR23_FLASH_ID 0x00cd7114u
#define G7P_BR23_CHIP_KEY 0x4317u
/* The G7 Pro USB receiver ("dongle", notes/19): 512 KB flash, same chip key.
 * Only the sectors of its slot B, [0x40000, 0x7D000), may be written; its VM
 * (0x7DF00) and BTIF (0x7EF00) are above, its boot chain and slot A below. */
#define G7P_DONGLE_FLASH_ID 0x00856013u
#define G7P_DONGLE_WRITE_MIN 0x00040000u
#define G7P_DONGLE_WRITE_END 0x0007d000u
#define G7P_BR23_DEV_TYPE 0x03u /* SPI0 NOR */

#define G7P_STORAGE_MAGIC_0 'G'
#define G7P_STORAGE_MAGIC_1 '7'
#define G7P_STORAGE_MAGIC_2 'P'
#define G7P_STORAGE_MAGIC_3 'F'
#define G7P_STORAGE_VERSION 1u

#define G7P_STORAGE_HEADER_SIZE 64u
#define G7P_STORAGE_HEADER_CRC_COVER 28u /* bytes [0..27] */

enum {
    G7P_STATE_EMPTY = 0,
    G7P_STATE_PENDING = 1,
    G7P_STATE_DONE = 2,
    G7P_STATE_FAILED = 3,
};

/*
 * Header CRC32 (zlib polynomial) covers the first 28 bytes.  The rest of the
 * 4 KiB header sector is programmed as 0xFF.  Erased flash (all 0xFF) is read
 * as EMPTY by g7p_storage_read_header().
 */
typedef struct __attribute__((packed)) G7pStorageHeader {
    uint8_t magic[4];       /* "G7PF" */
    uint16_t version;       /* 1 */
    uint16_t state;         /* G7P_STATE_* */
    uint32_t loader_len;    /* actual br23loader.bin length (11264) */
    uint32_t loader_crc;    /* CRC32 of loader_len bytes at loader area */
    uint32_t image_len;     /* actual g7pro-slot.bin length */
    uint32_t image_crc;     /* CRC32 of image bytes at image area */
    uint32_t app_addr;      /* controller flash address, fixed 0x86000 */
    uint32_t header_crc;    /* CRC32 over bytes [0..27] */
    uint8_t reserved[32];
} G7pStorageHeader;

#endif /* G7P_STORAGE_LAYOUT_H */
