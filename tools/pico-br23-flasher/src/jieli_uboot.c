/*
 * jieli_uboot.c - BR23 UBOOT1.00 / LoaderV2 protocol, restricted subset.
 *
 * Adapted from FM-1 Transporter (MIT, Copyright (c) 2026 kurogedelic).
 * See LICENSE.  Ported from jl-uboot-tool (jltech/uboot.py, cipher.py, crc.py).
 */

#include "jieli_uboot.h"

#include <string.h>

#include "pico/stdlib.h"
#include "hardware/flash.h"

#include "g7p_storage.h"
#include "log.h"
#include "pio_host.h"

#define LOADER_ADDR 0x12000u
#define LOADER_ARG 0x0001

/* ROM UBOOT1.00 */
#define CMD_WRITE_MEMORY 0xFB06
#define CMD_READ_MEMORY 0xFD07
#define CMD_JUMP 0xFB08
/* LoaderV2 */
#define CMD_ERASE_SECTOR 0xFB01
#define CMD_WRITE_FLASH 0xFB04
#define CMD_READ_FLASH 0xFD05
#define CMD_READ_KEY 0xFC09
#define CMD_GET_ONLINE_DEVICE 0xFC0A
#define CMD_GET_USB_BUFF_SIZE 0xFC14
#define CMD_RUN_APP 0xFC0C

#define KEEPALIVE_MS 1000 /* the loader resets the chip after ~3 s without a command */
#define LOADER_SUBCHUNK 64 /* one full-speed USB packet per ROM mem_write */
#define BOT_RETRY_TRIES 3
#define BOT_RETRY_DELAY_MS 5

static uint8_t loader_buf[JL_LOADER_SIZE]; /* uploaded by host or Pico storage */
static uint32_t loader_len;
static bool loader_running;
static uint16_t read_chunk = JL_IO_SIZE;
static uint64_t last_cmd_us;
static uint32_t write_min, write_end; /* 0, 0: target not identified yet */

static uint8_t __attribute__((aligned(4))) resp[16];
static uint8_t __attribute__((aligned(4))) block[JL_ROM_BLOCK];
static uint8_t __attribute__((aligned(4))) rom_buf[JL_IO_SIZE];

void jl_reset(void) {
    loader_running = false;
    read_chunk = JL_IO_SIZE;
    write_min = write_end = 0;
}

bool jl_have_loader(void) {
    return loader_len == JL_LOADER_SIZE;
}

bool jl_loader_load(uint32_t off, const uint8_t *data, uint32_t len) {
    if (off == 0) loader_len = 0;
    if (off != loader_len || len > JL_LOADER_SIZE - off) return false;
    memcpy(&loader_buf[off], data, len);
    loader_len += len;
    return true;
}

/* Load br23loader.bin from the fixed Pico XIP staging area and check it
 * against the known CRC32. This lets diagnostic commands (info) test loader
 * upload without going through the PENDING auto-flash header. */
static bool jl_loader_load_from_store(void) {
    const uint8_t *loader = (const uint8_t *)(XIP_BASE + PICO_STORAGE_LOADER_OFF);
    uint32_t crc = g7p_crc32(0, loader, JL_LOADER_SIZE);
    if (crc != G7P_BR23_LOADER_CRC32) {
        dlog("JL: staged br23loader CRC %08lX != expected %08lX", (unsigned long)crc,
             (unsigned long)G7P_BR23_LOADER_CRC32);
        return false;
    }
    loader_len = 0;
    for (uint32_t off = 0; off < JL_LOADER_SIZE; off += PICO_STORAGE_SECTOR_SIZE) {
        uint32_t n = JL_LOADER_SIZE - off;
        if (n > PICO_STORAGE_SECTOR_SIZE) n = PICO_STORAGE_SECTOR_SIZE;
        if (!jl_loader_load(off, &loader[off], n)) return false;
    }
    return true;
}

/* CRC-16/XMODEM (poly 0x1021, no reflection), with caller-supplied init. */
uint16_t jl_crc16(const uint8_t *data, uint32_t len, uint16_t crc) {
    for (uint32_t i = 0; i < len; i++) {
        crc ^= (uint16_t)data[i] << 8;
        for (int b = 0; b < 8; b++) {
            crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

/* jl_crc_cipher with key 0xFFFFFFFF. The magic is a fixed 16-byte GB2312
 * string from the JieLi tools. */
static void jl_crc_cipher(uint8_t *buf, uint32_t len) {
    static const uint8_t magic[16] = {
        0xC3, 0xCF, 0xC0, 0xE8, 0xCE, 0xD2, 0xB0, 0xAE,
        0xC4, 0xE3, 0xA3, 0xAC, 0xD3, 0xF1, 0xC1, 0xD6,
    };
    static const uint8_t key_hi[2] = {0xFF, 0xFF};
    uint16_t crc = jl_crc16(key_hi, 2, 0xFFFF);
    for (uint32_t i = 0; i < len; i++) {
        crc = jl_crc16(&magic[i % 16], 1, crc);
        buf[i] ^= (uint8_t)crc;
    }
}

static void put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

/* CDB = cmd (u16 BE) + args, padded with 0xFF to 16 bytes. */
static void make_cdb(uint8_t cdb[16], uint16_t cmd, const uint8_t *args, uint8_t nargs) {
    memset(cdb, 0xFF, 16);
    cdb[0] = (uint8_t)(cmd >> 8);
    cdb[1] = (uint8_t)cmd;
    if (nargs) memcpy(&cdb[2], args, nargs);
}

static void bot_retry_pause(void) {
    if (!g7p_host_bot_reset()) dlog("JL: BOT reset incomplete; continuing retry");
    sleep_ms(BOT_RETRY_DELAY_MS);
}

/* cmd_exec: 16-byte data-IN, resp[0:2] echoes the command. */
static bool cmd_exec(uint16_t cmd, const uint8_t *args, uint8_t nargs) {
    uint8_t cdb[16];
    uint32_t got = 0;
    make_cdb(cdb, cmd, args, nargs);
    last_cmd_us = time_us_64();
    if (!g7p_host_bot(cdb, 16, true, resp, sizeof(resp), &got)) {
        dlog("JL: cmd %04X failed", cmd);
        return false;
    }
    uint16_t echo = (uint16_t)(resp[0] << 8 | resp[1]);
    if (echo != cmd) {
        dlog("JL: cmd %04X answered as %04X", cmd, echo);
        return false;
    }
    return true;
}

/* Retry an idempotent command after a BOT Reset + CLEAR_FEATURE(HALT). */
static bool cmd_exec_retry(uint16_t cmd, const uint8_t *args, uint8_t nargs) {
    for (int attempt = 1; attempt <= BOT_RETRY_TRIES; attempt++) {
        if (cmd_exec(cmd, args, nargs)) return true;
        if (attempt < BOT_RETRY_TRIES) {
            dlog("JL: cmd %04X attempt %d/%d failed; resetting BOT", cmd, attempt,
                 BOT_RETRY_TRIES);
            bot_retry_pause();
        }
    }
    return false;
}

bool jl_ensure_loader(void) {
    if (loader_running) return true;
    if (!g7p_host_uboot_ready()) {
        dlog("JL: no UBOOT mounted");
        return false;
    }
    if (!jl_have_loader()) {
        if (!jl_loader_load_from_store()) {
            dlog("JL: br23loader not staged/valid");
            return false;
        }
    }
    dlog("JL: uploading br23loader (%u bytes) to %08lX", (unsigned)JL_LOADER_SIZE,
         (unsigned long)LOADER_ADDR);

    /* br23loader.bin is shipped pre-ciphered per 512-byte block (MengLi in
     * usb-loaders.yaml, menglicrypt=false in jluboottool.py). Decrypt each
     * block to plaintext in RAM, then send it as 64-byte single-packet
     * CMD_WRITE_MEMORY transfers: jl_rom_mem_write() ciphers each transfer
     * from cipher offset 0 and BR23 ROM decrypts each transfer from offset 0
     * (memory-rw-mengli-crypt), so plaintext lands at LOADER_ADDR without a
     * multi-packet bulk OUT burst. */
    for (uint32_t off = 0; off < JL_LOADER_SIZE; off += JL_ROM_BLOCK) {
        uint16_t n = (uint16_t)((JL_LOADER_SIZE - off) < JL_ROM_BLOCK
                                    ? (JL_LOADER_SIZE - off) : JL_ROM_BLOCK);
        memcpy(block, &loader_buf[off], n);
        jl_crc_cipher(block, n);

        for (uint16_t sub = 0; sub < n; sub += LOADER_SUBCHUNK) {
            uint16_t m = (uint16_t)((n - sub) < LOADER_SUBCHUNK ? (n - sub)
                                                                : LOADER_SUBCHUNK);
            bool ok = false;
            for (int attempt = 1; attempt <= BOT_RETRY_TRIES && !ok; attempt++) {
                ok = jl_rom_mem_write(LOADER_ADDR + off + sub, &block[sub], m);
                if (!ok && attempt < BOT_RETRY_TRIES) {
                    dlog("JL: loader write +%04lX (%u B) attempt %d/%d failed; resetting BOT",
                         (unsigned long)(off + sub), m, attempt, BOT_RETRY_TRIES);
                    bot_retry_pause();
                }
            }
            if (!ok) {
                dlog("JL: loader block at +%lu failed", (unsigned long)off);
                return false;
            }
        }
    }

    uint8_t args[6];
    put_be32(args, LOADER_ADDR);
    args[4] = (uint8_t)(LOADER_ARG >> 8);
    args[5] = (uint8_t)LOADER_ARG;
    bool jump_ok = cmd_exec(CMD_JUMP, args, sizeof(args));
    if (!jump_ok) {
        dlog("JL: jump response lost/failed; probing whether the loader started");
        bot_retry_pause();
    }

    /* BR23 loader I/O buffer is small (256 B). Query it and fall back to
     * 256-byte reads if the command is unsupported. A lost jump response is
     * only an error if the loader does not answer this probe. */
    read_chunk = JL_IO_SIZE;
    bool alive = false;
    for (int attempt = 1; attempt <= BOT_RETRY_TRIES && !alive; attempt++) {
        if (cmd_exec(CMD_GET_USB_BUFF_SIZE, NULL, 0)) {
            alive = true;
            uint32_t size = (uint32_t)resp[2] << 24 | (uint32_t)resp[3] << 16 |
                            (uint32_t)resp[4] << 8 | resp[5];
            uint32_t chunk = size > JL_READ_MAX ? JL_READ_MAX : size;
            chunk -= chunk % JL_IO_SIZE;
            if (chunk >= JL_IO_SIZE) read_chunk = (uint16_t)chunk;
            dlog("JL: loader USB buffer %lu bytes, reading %u at a time", (unsigned long)size,
                 read_chunk);
            break;
        }
        if (attempt < BOT_RETRY_TRIES) bot_retry_pause();
    }
    if (!jump_ok && !alive) {
        dlog("JL: loader did not answer after jump");
        return false;
    }
    if (alive && !jump_ok) dlog("JL: loader answered after lost jump response");
    if (!alive) dlog("JL: loader buffer query failed; using %u-byte chunks", read_chunk);

    loader_running = true;
    last_cmd_us = time_us_64();
    dlog("JL: loader running");
    return true;
}

uint16_t jl_read_chunk(void) {
    return read_chunk;
}

bool jl_info(jl_info_t *info) {
    if (!jl_ensure_loader()) return false;

    uint8_t args[4];
    put_be32(args, 0x00AC6900);
    if (!cmd_exec_retry(CMD_READ_KEY, args, sizeof(args))) return false;
    /* payload = resp[2:]; key = cipher(reverse(payload[4:6])) as u16 LE */
    uint8_t k[2] = {resp[2 + 5], resp[2 + 4]};
    jl_crc_cipher(k, 2);
    info->chip_key = (uint16_t)(k[0] | k[1] << 8);

    if (!cmd_exec_retry(CMD_GET_ONLINE_DEVICE, NULL, 0)) return false;
    const uint8_t *p = &resp[2];
    info->dev_type = p[0];
    info->flash_id = (uint32_t)p[2] | (uint32_t)p[3] << 8 | (uint32_t)p[4] << 16 |
                     (uint32_t)p[5] << 24;
    return true;
}

bool jl_flash_read(uint32_t addr, uint16_t len, uint8_t *buf) {
    if (len > JL_READ_MAX) return false;
    if (!jl_ensure_loader()) return false;

    uint8_t args[6];
    put_be32(args, addr);
    args[4] = (uint8_t)(len >> 8);
    args[5] = (uint8_t)len;

    uint8_t cdb[16];
    make_cdb(cdb, CMD_READ_FLASH, args, sizeof(args));
    for (int attempt = 1; attempt <= BOT_RETRY_TRIES; attempt++) {
        uint32_t got = 0;
        last_cmd_us = time_us_64();
        if (g7p_host_bot(cdb, 16, true, buf, len, &got) && got == len) return true;
        dlog("JL: flash read %06lX+%u attempt %d/%d failed (got %lu)", (unsigned long)addr,
             len, attempt, BOT_RETRY_TRIES, (unsigned long)got);
        if (attempt < BOT_RETRY_TRIES) bot_retry_pause();
    }
    return false;
}

bool jl_write_range(uint32_t *min, uint32_t *end) {
    if (!write_end) {
        jl_info_t info;
        if (!jl_info(&info)) return false;
        if (info.chip_key != JL_CHIP_KEY || info.dev_type != G7P_BR23_DEV_TYPE) return false;
        if (info.flash_id == G7P_BR23_FLASH_ID) {
            write_min = G7P_APP_FLASH_ADDR;
            write_end = G7P_APP_FLASH_ADDR + G7P_APP_MAX_LEN;
        } else if (info.flash_id == G7P_DONGLE_FLASH_ID) {
            write_min = G7P_DONGLE_WRITE_MIN;
            write_end = G7P_DONGLE_WRITE_END;
        } else {
            return false;
        }
    }
    *min = write_min;
    *end = write_end;
    return true;
}

bool jl_flash_write_sector(uint32_t addr, const uint8_t *data) {
    uint32_t min, end;
    if (!jl_write_range(&min, &end)) {
        dlog("JL: write to %06lX refused (unknown target)", (unsigned long)addr);
        return false;
    }
    if (addr < min || addr >= end || (addr % JL_SECTOR_SIZE)) {
        dlog("JL: write to %06lX refused (allowed: %06lX-%06lX, 4 KiB aligned)",
             (unsigned long)addr, (unsigned long)min, (unsigned long)end);
        return false;
    }

    uint8_t args[9];
    put_be32(args, addr);
    if (!cmd_exec_retry(CMD_ERASE_SECTOR, args, 4)) {
        dlog("JL: erase %06lX failed", (unsigned long)addr);
        return false;
    }

    for (uint32_t off = 0; off < JL_SECTOR_SIZE; off += JL_IO_SIZE) {
        memcpy(block, &data[off], JL_IO_SIZE);
        put_be32(args, addr + off);
        args[4] = (uint8_t)(JL_IO_SIZE >> 8);
        args[5] = (uint8_t)JL_IO_SIZE;
        args[6] = 0x00;
        uint16_t crc = jl_crc16(block, JL_IO_SIZE, 0);
        args[7] = (uint8_t)crc; /* LE */
        args[8] = (uint8_t)(crc >> 8);

        uint8_t cdb[16];
        make_cdb(cdb, CMD_WRITE_FLASH, args, sizeof(args));
        bool ok = false;
        for (int attempt = 1; attempt <= BOT_RETRY_TRIES && !ok; attempt++) {
            last_cmd_us = time_us_64();
            ok = g7p_host_bot(cdb, 16, false, block, JL_IO_SIZE, NULL);
            if (!ok && attempt < BOT_RETRY_TRIES) {
                dlog("JL: flash write %06lX attempt %d/%d failed; resetting BOT",
                     (unsigned long)(addr + off), attempt, BOT_RETRY_TRIES);
                bot_retry_pause();
            }
        }
        if (!ok) {
            dlog("JL: write %06lX failed", (unsigned long)(addr + off));
            return false;
        }
    }

    for (uint32_t off = 0; off < JL_SECTOR_SIZE; off += JL_IO_SIZE) {
        if (!jl_flash_read(addr + off, JL_IO_SIZE, block)) return false;
        if (memcmp(block, &data[off], JL_IO_SIZE) != 0) {
            dlog("JL: verify %06lX failed", (unsigned long)(addr + off));
            return false;
        }
    }
    return true;
}

bool jl_run_app(void) {
    if (!loader_running) return false;
    uint8_t args[4];
    put_be32(args, 1);
    dlog("JL: RUN_APP - controller leaves UBOOT and boots its firmware");
    /* The chip may reset before it answers; either way the loader is gone. */
    cmd_exec(CMD_RUN_APP, args, sizeof(args));
    loader_running = false;
    return true;
}

void jl_keepalive(void) {
    if (!loader_running || !g7p_host_uboot_ready()) return;
    if (time_us_64() - last_cmd_us < KEEPALIVE_MS * 1000ull) return;
    if (!cmd_exec_retry(CMD_GET_ONLINE_DEVICE, NULL, 0)) dlog("JL: keepalive failed");
}

/*--------------------------------------------------------------------+
 * RAM-run (ROM UBOOT1.00 stage only)
 *--------------------------------------------------------------------+
 * BR23 UBOOT1.00 is memory-rw-mengli-crypt like WL82: every memory
 * write/read goes through jl_crc_cipher per transfer. Refuse to run once
 * the loader is up: it lives at LOADER_ADDR and would be clobbered.
 */

bool jl_loader_running(void) {
    return loader_running;
}

bool jl_rom_mem_write(uint32_t addr, const uint8_t *data, uint16_t len) {
    if (loader_running || !len || len > JL_IO_SIZE) return false;
    memcpy(rom_buf, data, len);
    jl_crc_cipher(rom_buf, len);
    uint8_t args[9];
    put_be32(args, addr);
    args[4] = (uint8_t)(len >> 8);
    args[5] = (uint8_t)len;
    args[6] = 0x00;
    uint16_t crc = jl_crc16(rom_buf, len, 0);
    args[7] = (uint8_t)crc; /* LE */
    args[8] = (uint8_t)(crc >> 8);
    uint8_t cdb[16];
    make_cdb(cdb, CMD_WRITE_MEMORY, args, sizeof(args));
    last_cmd_us = time_us_64();
    return g7p_host_bot(cdb, 16, false, rom_buf, len, NULL);
}

bool jl_rom_mem_read(uint32_t addr, uint16_t len, uint8_t *out) {
    if (loader_running || !len || len > JL_IO_SIZE) return false;
    uint8_t args[6];
    put_be32(args, addr);
    args[4] = (uint8_t)(len >> 8);
    args[5] = (uint8_t)len;
    uint8_t cdb[16];
    make_cdb(cdb, CMD_READ_MEMORY, args, sizeof(args));
    uint32_t got = 0;
    last_cmd_us = time_us_64();
    if (!g7p_host_bot(cdb, 16, true, rom_buf, len, &got) || got != len) return false;
    jl_crc_cipher(rom_buf, len);
    memcpy(out, rom_buf, len);
    return true;
}

bool jl_rom_jump(uint32_t addr, uint16_t arg) {
    if (loader_running) return false;
    uint8_t args[6];
    put_be32(args, addr);
    args[4] = (uint8_t)(arg >> 8);
    args[5] = (uint8_t)arg;
    return cmd_exec(CMD_JUMP, args, sizeof(args));
}
