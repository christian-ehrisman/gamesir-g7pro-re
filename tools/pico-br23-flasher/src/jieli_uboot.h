/*
 * jieli_uboot.h - JieLi BR23 UBOOT1.00 + br23loader (LoaderV2) subset.
 *
 * Adapted from FM-1 Transporter (MIT, Copyright (c) 2026 kurogedelic).
 * See LICENSE.  Protocol reference: jl-uboot-tool (jltech/uboot.py).
 *
 * Core 1 only.  Writes are restricted to whole 4 KiB sectors inside the
 * slot-B application area of the target identified by its flash ID:
 * controller [0x86000, 0xFC000), dongle [0x40000, 0x7D000).  Everything else
 * (boot chain, VM, BTIF, key_mac) and any other chip is refused here,
 * whatever the host asks.
 * Deliberately absent: block/chip erase, chip-key write.  RAM writes exist only
 * for the loader upload and the ROM-stage RAM-run calls below.
 */
#ifndef JIELI_UBOOT_H
#define JIELI_UBOOT_H

#include <stdbool.h>
#include <stdint.h>

#include "storage_layout.h"

#define JL_CHIP_KEY G7P_BR23_CHIP_KEY
#define JL_FLASH_ID G7P_BR23_FLASH_ID
#define JL_FLASH_SIZE (1024u * 1024u)
#define JL_ROM_BLOCK 512            /* ROM memory-write block for loader upload */
#define JL_IO_SIZE 256              /* br23loader max I/O chunk (all commands) */
#define JL_READ_MAX 4096            /* largest READ_FLASH we issue (see jl_read_chunk) */
#define JL_SECTOR_SIZE 0x1000

/* Writable range of the attached target, by its flash ID (read from the chip
 * once per loader session). Unknown flash IDs have none. */
bool jl_write_range(uint32_t *min, uint32_t *end);

typedef struct {
    uint16_t chip_key;
    uint8_t dev_type;
    uint32_t flash_id;
} jl_info_t;

#define JL_LOADER_SIZE G7P_BR23_LOADER_LEN

/* Forget loader state (call on every new mount). */
void jl_reset(void);

/* True once the host has uploaded the whole loader. */
bool jl_have_loader(void);

/* Stores a loader chunk; chunks must arrive in order, starting at off 0. */
bool jl_loader_load(uint32_t off, const uint8_t *data, uint32_t len);

/* Uploads br23loader.bin to RAM and jumps to it, once per mount. */
bool jl_ensure_loader(void);

bool jl_info(jl_info_t *info);

/* READ_FLASH size to use: the loader's USB buffer size (GET_USB_BUFF_SIZE),
 * clamped to [JL_IO_SIZE, JL_READ_MAX] in 256-byte steps. */
uint16_t jl_read_chunk(void);

/* Reads len (<= JL_READ_MAX) bytes of SPI flash at addr into buf.
 * buf must be word-aligned RAM. */
bool jl_flash_read(uint32_t addr, uint16_t len, uint8_t *buf);

/* Erases one 4 KiB sector, writes it and reads it back. Returns false (and
 * touches nothing) if addr is outside the writable area or misaligned. */
bool jl_flash_write_sector(uint32_t addr, const uint8_t *data);

/* LoaderV2 RUN_APP: leave UBOOT and boot the installed firmware. No write. */
bool jl_run_app(void);

/* Sends a harmless GET_ONLINE_DEVICE if the loader has been idle for 1 s.
 * The loader resets the chip after ~3 s without a command. */
void jl_keepalive(void);

uint16_t jl_crc16(const uint8_t *data, uint32_t len, uint16_t crc);

/* RAM-run, ROM UBOOT1.00 stage only (refused once the loader runs). */
bool jl_loader_running(void);
bool jl_rom_mem_write(uint32_t addr, const uint8_t *data, uint16_t len);
bool jl_rom_mem_read(uint32_t addr, uint16_t len, uint8_t *out);
bool jl_rom_jump(uint32_t addr, uint16_t arg);

#endif /* JIELI_UBOOT_H */
