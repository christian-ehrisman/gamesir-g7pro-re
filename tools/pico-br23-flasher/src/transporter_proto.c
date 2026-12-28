/*
 * transporter_proto.c - data channel between host tool and the flasher.
 *
 * Adapted from FM-1 Transporter (MIT, Copyright (c) 2026 kurogedelic).
 * See LICENSE.
 */

#include "transporter_proto.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pico/stdlib.h"
#include "hardware/sync.h"
#include "hardware/watchdog.h"
#include "tusb.h"

#include "g7p_flash.h"
#include "g7p_storage.h"
#include "jieli_uboot.h"
#include "log.h"
#include "pio_host.h"
#include "recovery.h"
#include "storage_layout.h"

#define DATA_ITF 1
#define TX_SIZE 16384 /* power of two */
#define LINE_MAX 96

enum {
    RX_NONE = 0,
    RX_SECTOR,  /* payload for core 1 wsec/ldr/memw */
    RX_STORAGE, /* payload for core 0 sloader/simage */
    RX_DISCARD, /* consume a rejected payload without parsing it as commands */
};

/* core 0 -> core 1: one request line at a time, plus binary payload. */
static char rx_line[LINE_MAX];
static unsigned rx_len;
static uint8_t __attribute__((aligned(4))) sector[JL_SECTOR_SIZE];
static uint8_t __attribute__((aligned(4))) storage_sector[PICO_STORAGE_SECTOR_SIZE];
static unsigned sector_fill;
static int rx_binary_mode;
static unsigned rx_expect;
static char req[LINE_MAX];
static volatile bool req_pending;
static volatile bool core1_busy;

/* core 0 local work queue (storage commands and status). */
static char core0_req[LINE_MAX];
static volatile bool core0_req_pending;

/* core 1 -> core 0: output stream with backpressure. */
static uint8_t tx[TX_SIZE];
static volatile uint32_t tx_head; /* core 1 */
static volatile uint32_t tx_tail; /* core 0 */

static uint8_t __attribute__((aligned(4))) io[JL_READ_MAX];

/*--------------------------------------------------------------------+
 * core 0 helpers
 *--------------------------------------------------------------------*/

static void c0_reply(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void c0_reply(const char *fmt, ...) {
    char line[320];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof(line) - 2, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (n > (int)sizeof(line) - 3) n = (int)sizeof(line) - 3;
    line[n++] = '\n';
    line[n] = 0;
    tud_cdc_n_write_str(DATA_ITF, line);
    tud_cdc_n_write_flush(DATA_ITF);
}

static void queue_core0(const char *line) {
    if (core0_req_pending) { /* one request at a time; drop extras */
        c0_reply("ERR busy");
        return;
    }
    strncpy(core0_req, line, sizeof(core0_req) - 1);
    core0_req[sizeof(core0_req) - 1] = 0;
    __dmb();
    core0_req_pending = true;
}

static void discard_binary(unsigned n) {
    sector_fill = 0;
    rx_expect = n;
    rx_binary_mode = RX_DISCARD;
}

static bool is_core0_line(const char *line) {
    return !strcmp(line, "status") || !strcmp(line, "sstatus") ||
           !strncmp(line, "scommit ", 8) || !strcmp(line, "sflash") ||
           !strcmp(line, "sclear") || !strncmp(line, "sloader ", 8) ||
           !strncmp(line, "simage ", 7);
}

void g7p_proto_rx(const char *buf, unsigned len) {
    for (unsigned i = 0; i < len; i++) {
        if (rx_binary_mode != RX_NONE) {
            unsigned n = len - i;
            if (n > rx_expect - sector_fill) n = rx_expect - sector_fill;
            if (rx_binary_mode == RX_SECTOR) {
                memcpy(&sector[sector_fill], &buf[i], n);
            } else if (rx_binary_mode == RX_STORAGE) {
                memcpy(&storage_sector[sector_fill], &buf[i], n);
            }
            sector_fill += n;
            i += n - 1;
            if (sector_fill == rx_expect) {
                int mode = rx_binary_mode;
                rx_binary_mode = RX_NONE;
                if (mode == RX_STORAGE) {
                    /* core0_req holds sloader/simage; publish only now that
                     * the 4096-byte payload has arrived in storage_sector. */
                    __dmb();
                    core0_req_pending = true;
                } else if (mode == RX_SECTOR) {
                    __dmb();
                    req_pending = true; /* req holds the core1 line */
                }
            }
            continue;
        }

        char c = buf[i];
        if (c == '\r') continue;
        if (c != '\n') {
            if (rx_len < LINE_MAX - 1) rx_line[rx_len++] = c;
            continue;
        }
        rx_line[rx_len] = 0;
        rx_len = 0;

        if (!strcmp(rx_line, "ping")) {
            c0_reply("PONG");
            continue;
        }
        if (!strcmp(rx_line, "rekey")) {
            if (g7p_flash_locked()) {
                c0_reply("ERR busy-flash");
                continue;
            }
            c0_reply("OK rekey");
            extern void g7p_rekey(void);
            g7p_rekey();
            continue;
        }

        if (is_core0_line(rx_line)) {
            if (!strncmp(rx_line, "sloader ", 8) || !strncmp(rx_line, "simage ", 7)) {
                /* sloader <off> <len> <crc32>, then <len> raw bytes (len=4096) */
                char tmp[LINE_MAX];
                strncpy(tmp, rx_line, sizeof(tmp) - 1);
                tmp[sizeof(tmp) - 1] = 0;
                char *argv[5] = {0};
                int argc = 0;
                for (char *tok = strtok(tmp, " \t"); tok && argc < 5;
                     tok = strtok(NULL, " \t")) {
                    argv[argc++] = tok;
                }
                unsigned long n = argc >= 3 ? strtoul(argv[2], NULL, 0) : 0;
                if (argc == 4 && n == PICO_STORAGE_SECTOR_SIZE) {
                    if (g7p_flash_locked() || core0_req_pending) {
                        c0_reply("ERR busy");
                        discard_binary((unsigned)n);
                        continue;
                    }
                    strncpy(core0_req, rx_line, sizeof(core0_req) - 1);
                    core0_req[sizeof(core0_req) - 1] = 0;
                    /* Do not set core0_req_pending until the payload arrives. */
                    sector_fill = 0;
                    rx_expect = (unsigned)n;
                    rx_binary_mode = RX_STORAGE;
                    continue;
                }
                c0_reply("ERR args");
                continue;
            }
            queue_core0(rx_line);
            continue;
        }

        if (req_pending || core1_busy) continue; /* drop extras while core 1 is busy */
        strncpy(req, rx_line, sizeof(req) - 1);
        req[sizeof(req) - 1] = 0;

        if (!strncmp(rx_line, "wsec ", 5)) {
            sector_fill = 0;
            rx_expect = JL_SECTOR_SIZE;
            rx_binary_mode = RX_SECTOR;
            continue;
        }
        if (!strncmp(rx_line, "ldr ", 4)) {
            char *a = strchr(rx_line + 4, ' ');
            unsigned long n = a ? strtoul(a + 1, NULL, 0) : 0;
            if (n >= 1 && n <= JL_SECTOR_SIZE) {
                sector_fill = 0;
                rx_expect = (unsigned)n;
                rx_binary_mode = RX_SECTOR;
                continue;
            }
        }
        if (!strncmp(rx_line, "memw ", 5)) {
            char *p = strchr(rx_line + 5, ' ');
            unsigned long n = p ? strtoul(p + 1, NULL, 0) : 0;
            if (n >= 1 && n <= JL_SECTOR_SIZE) {
                sector_fill = 0;
                rx_expect = (unsigned)n;
                rx_binary_mode = RX_SECTOR;
                continue;
            }
        }
        __dmb();
        req_pending = true;
    }
}

/* Core 0: handle status/scommit/sflash/sclear/sloader/simage. */
static void handle_core0_request(void) {
    if (!core0_req_pending) return;
    char line[LINE_MAX];
    memcpy(line, core0_req, sizeof(line));
    line[sizeof(line) - 1] = 0;
    __dmb();
    core0_req_pending = false;

    char *argv[6] = {0};
    int argc = 0;
    for (char *tok = strtok(line, " \t"); tok && argc < 6; tok = strtok(NULL, " \t")) {
        argv[argc++] = tok;
    }
    if (!argc) return;

    bool modifies = !strcmp(argv[0], "scommit") || !strcmp(argv[0], "sflash") ||
                    !strcmp(argv[0], "sclear") || !strcmp(argv[0], "sloader") ||
                    !strcmp(argv[0], "simage");
    if (modifies && g7p_flash_locked()) {
        c0_reply("ERR busy-flash");
        return;
    }

    if (!strcmp(argv[0], "status") || !strcmp(argv[0], "sstatus")) {
        G7pStorageHeader hdr;
        bool valid = g7p_storage_read_header(&hdr);
        uint16_t state = valid ? hdr.state : G7P_STATE_EMPTY;
        c0_reply("OK uboot=%d mounted=%d hdr=%d state=%s loader_len=%lu image_len=%lu "
                 "app_addr=%06lX loader_crc=%08lX image_crc=%08lX phase=%s done=%lu total=%lu "
                 "err=%u current=%06lX",
                 g7p_host_uboot_ready() ? 1 : 0, g7p_pio_host_mounted() ? 1 : 0, valid ? 1 : 0,
                 g7p_storage_state_name(state), valid ? (unsigned long)hdr.loader_len : 0ul,
                 valid ? (unsigned long)hdr.image_len : 0ul,
                 valid ? (unsigned long)hdr.app_addr : 0ul,
                 valid ? (unsigned long)hdr.loader_crc : 0ul,
                 valid ? (unsigned long)hdr.image_crc : 0ul,
                 g7p_phase_name(g7p_progress.phase),
                 (unsigned long)g7p_progress.done_sectors,
                 (unsigned long)g7p_progress.total_sectors, (unsigned)g7p_progress.error,
                 (unsigned long)g7p_progress.current_addr);
        return;
    }

    if (!strcmp(argv[0], "scommit")) {
        if (argc != 4) {
            c0_reply("ERR args");
            return;
        }
        uint32_t llen = (uint32_t)strtoul(argv[1], NULL, 0);
        uint32_t ilen = (uint32_t)strtoul(argv[2], NULL, 0);
        uint32_t addr = (uint32_t)strtoul(argv[3], NULL, 0);
        G7pStorageHeader hdr;
        if (!g7p_storage_commit(llen, ilen, addr, &hdr)) {
            c0_reply("ERR commit");
            return;
        }
        c0_reply("OK state=PENDING loader_crc=%08lX image_crc=%08lX",
                 (unsigned long)hdr.loader_crc, (unsigned long)hdr.image_crc);
        return;
    }

    if (!strcmp(argv[0], "sflash")) {
        G7pStorageHeader hdr;
        if (!g7p_storage_read_header(&hdr)) {
            c0_reply("ERR not-committed");
            return;
        }
        if (hdr.state != G7P_STATE_PENDING && !g7p_storage_set_state(G7P_STATE_PENDING)) {
            c0_reply("ERR state");
            return;
        }
        c0_reply("OK rekey");
        dlog("PROTO: sflash requested - rebooting into forced USB_KEY auto-flash");
        watchdog_hw->scratch[0] = G7P_REKEY_MAGIC;
        watchdog_reboot(0, 0, 150);
        return;
    }

    if (!strcmp(argv[0], "sclear")) {
        c0_reply(g7p_storage_clear() ? "OK" : "ERR clear");
        return;
    }

    if (!strcmp(argv[0], "sloader") || !strcmp(argv[0], "simage")) {
        bool is_loader = !strcmp(argv[0], "sloader");
        if (argc != 4) {
            c0_reply("ERR args");
            return;
        }
        uint32_t off = (uint32_t)strtoul(argv[1], NULL, 0);
        uint32_t len = (uint32_t)strtoul(argv[2], NULL, 0);
        uint32_t crc = (uint32_t)strtoul(argv[3], NULL, 16);
        uint32_t area = is_loader ? PICO_STORAGE_LOADER_OFF : PICO_STORAGE_IMAGE_OFF;
        dlog("PROTO: %s sector %06lX crc %08lX", is_loader ? "sloader" : "simage",
             (unsigned long)off, (unsigned long)crc);
        bool ok = g7p_storage_write_chunk(area, off, storage_sector, len, crc);
        c0_reply(ok ? "OK" : "ERR storage");
        return;
    }

    c0_reply("ERR unknown");
}

void g7p_proto_drain(void) {
    if (!tud_cdc_n_connected(DATA_ITF)) {
        tx_tail = tx_head; /* nobody listening; discard */
        return;
    }
    for (;;) {
        uint32_t h = tx_head;
        __dmb();
        uint32_t t = tx_tail;
        if (h == t) break;
        uint32_t avail = tud_cdc_n_write_available(DATA_ITF);
        if (!avail) break;
        uint32_t idx = t & (TX_SIZE - 1);
        uint32_t n = h - t;
        if (n > TX_SIZE - idx) n = TX_SIZE - idx;
        if (n > avail) n = avail;
        n = tud_cdc_n_write(DATA_ITF, &tx[idx], n);
        __dmb();
        tx_tail = t + n;
    }
    tud_cdc_n_write_flush(DATA_ITF);
}

void g7p_proto_core0_poll(void) {
    handle_core0_request();
}

/*--------------------------------------------------------------------+
 * core 1
 *--------------------------------------------------------------------*/

static void tx_bytes(const void *data, uint32_t len) {
    const uint8_t *p = data;
    while (len) {
        uint32_t h = tx_head;
        uint32_t space = TX_SIZE - (h - tx_tail);
        if (!space) {
            tight_loop_contents(); /* core 0 is draining */
            continue;
        }
        uint32_t n = len < space ? len : space;
        for (uint32_t i = 0; i < n; i++) tx[(h + i) & (TX_SIZE - 1)] = p[i];
        __dmb();
        tx_head = h + n;
        p += n;
        len -= n;
    }
}

static void tx_line(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void tx_line(const char *fmt, ...) {
    char line[128];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof(line) - 1, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (n > (int)sizeof(line) - 2) n = (int)sizeof(line) - 2;
    line[n++] = '\n';
    tx_bytes(line, (uint32_t)n);
}

/* wsec <addr> <crc32>: write one 4 KiB sector (payload already received). */
static void do_write_sector(uint32_t addr, uint32_t crc) {
    uint32_t got = g7p_crc32(0, sector, JL_SECTOR_SIZE);
    if (got != crc) {
        tx_line("ERR crc %08lX", (unsigned long)got);
        return;
    }
    uint32_t min, end;
    if (!jl_write_range(&min, &end)) {
        tx_line("ERR target");
        return;
    }
    if (addr < min || addr >= end || (addr % JL_SECTOR_SIZE)) {
        tx_line("ERR range");
        return;
    }
    dlog("PROTO: write sector %06lX", (unsigned long)addr);
    tx_line(jl_flash_write_sector(addr, sector) ? "OK" : "ERR write");
}

static void do_read(uint32_t addr, uint32_t len) {
    if (len == 0 || addr >= JL_FLASH_SIZE || len > JL_FLASH_SIZE - addr) {
        tx_line("ERR range");
        return;
    }
    if (!jl_ensure_loader()) {
        tx_line("ERR loader");
        return;
    }

    dlog("PROTO: read %06lX+%lu", (unsigned long)addr, (unsigned long)len);
    uint64_t t0 = time_us_64();
    tx_line("DATA %lu", (unsigned long)len);

    uint32_t crc = 0;
    uint32_t chunk = jl_read_chunk();
    for (uint32_t off = 0; off < len; off += chunk) {
        uint16_t n = (uint16_t)((len - off) < chunk ? (len - off) : chunk);
        bool ok = false;
        for (int attempt = 0; attempt < 3 && !ok; attempt++) {
            ok = jl_flash_read(addr + off, n, io);
        }
        if (!ok) {
            memset(io, 0, n);
            tx_bytes(io, n);
            for (off += n; off < len; off += chunk) {
                uint32_t m = (len - off) < chunk ? (len - off) : chunk;
                tx_bytes(io, m);
            }
            tx_line("END FAIL");
            return;
        }
        crc = g7p_crc32(crc, io, n);
        tx_bytes(io, n);
    }

    tx_line("END %08lX", (unsigned long)crc);
    dlog("PROTO: read done, %lu bytes in %.2f s, crc32 %08lX", (unsigned long)len,
         (time_us_64() - t0) / 1e6, (unsigned long)crc);
}

/* memw <addr> <len> <crc32>: payload already in sector[0..len) */
static void do_memw(uint32_t addr, uint32_t len, uint32_t crc) {
    if (len < 1 || len > JL_SECTOR_SIZE) {
        tx_line("ERR len");
        return;
    }
    uint32_t got = g7p_crc32(0, sector, len);
    if (got != crc) {
        tx_line("ERR crc %08lX", (unsigned long)got);
        return;
    }
    if (jl_loader_running()) {
        tx_line("ERR loader-running");
        return;
    }
    for (uint32_t off = 0; off < len; off += JL_IO_SIZE) {
        uint16_t n = (uint16_t)((len - off) < JL_IO_SIZE ? (len - off) : JL_IO_SIZE);
        if (!jl_rom_mem_write(addr + off, &sector[off], n)) {
            tx_line("ERR memw at %08lX", (unsigned long)(addr + off));
            return;
        }
    }
    tx_line("OK");
}

/* memr <addr> <len>: DATA <len>, raw bytes, END <crc32> */
static void do_memr(uint32_t addr, uint32_t len) {
    if (len < 1 || len > JL_READ_MAX) {
        tx_line("ERR len");
        return;
    }
    if (jl_loader_running()) {
        tx_line("ERR loader-running");
        return;
    }
    for (uint32_t off = 0; off < len; off += JL_IO_SIZE) {
        uint16_t n = (uint16_t)((len - off) < JL_IO_SIZE ? (len - off) : JL_IO_SIZE);
        if (!jl_rom_mem_read(addr + off, n, &io[off])) {
            tx_line("ERR memr at %08lX", (unsigned long)(addr + off));
            return;
        }
    }
    tx_line("DATA %lu", (unsigned long)len);
    tx_bytes(io, len);
    tx_line("END %08lX", (unsigned long)g7p_crc32(0, io, len));
}

/* ldr <off> <len> <crc32>: payload already in sector[0..len) */
static void do_ldr(uint32_t off, uint32_t len, uint32_t crc) {
    uint32_t got = g7p_crc32(0, sector, len);
    if (got != crc) {
        tx_line("ERR crc %08lX", (unsigned long)got);
        return;
    }
    if (jl_loader_running()) {
        tx_line("ERR loader-running");
        return;
    }
    tx_line(jl_loader_load(off, sector, len) ? "OK" : "ERR loader-range");
}

/* jump <addr> <arg>: call RAM code through the ROM; it must return (< ~2 s) */
static void do_jump(uint32_t addr, uint32_t arg) {
    if (jl_loader_running()) {
        tx_line("ERR loader-running");
        return;
    }
    dlog("PROTO: jump %08lX arg %04lX", (unsigned long)addr, (unsigned long)arg);
    uint64_t t0 = time_us_64();
    bool ok = jl_rom_jump(addr, (uint16_t)arg);
    uint32_t ms = (uint32_t)((time_us_64() - t0) / 1000);
    if (ok) tx_line("OK ms=%lu", (unsigned long)ms);
    else tx_line("ERR jump ms=%lu", (unsigned long)ms);
}

void g7p_proto_poll(void) {
    if (!req_pending) {
        jl_keepalive();
        return;
    }
    __dmb();
    char line[LINE_MAX];
    memcpy(line, req, sizeof(line));
    __dmb();
    core1_busy = true;
    __dmb();
    req_pending = false;

    char *argv[4] = {0};
    int argc = 0;
    for (char *tok = strtok(line, " \t"); tok && argc < 4; tok = strtok(NULL, " \t")) {
        argv[argc++] = tok;
    }
    if (!argc) {
        __dmb();
        core1_busy = false;
        return;
    }

    if (!strcmp(argv[0], "status")) {
        tx_line("OK uboot=%d state=%s phase=%s", g7p_host_uboot_ready() ? 1 : 0,
                g7p_storage_state_name(G7P_STATE_EMPTY), g7p_phase_name(g7p_progress.phase));
    } else if (!strcmp(argv[0], "info")) {
        jl_info_t info;
        if (!g7p_host_uboot_ready()) {
            tx_line("ERR no-uboot");
        } else if (!jl_info(&info)) {
            tx_line("ERR info");
        } else {
            dlog("PROTO: chip key %04X, device type %u, flash id %06lX", info.chip_key,
                 info.dev_type, (unsigned long)info.flash_id);
            tx_line("OK key=%04X type=%u id=%06lX", info.chip_key, info.dev_type,
                    (unsigned long)info.flash_id);
        }
    } else if (!strcmp(argv[0], "read") && argc == 3) {
        if (!g7p_host_uboot_ready()) {
            tx_line("ERR no-uboot");
        } else {
            do_read(strtoul(argv[1], NULL, 0), strtoul(argv[2], NULL, 0));
        }
    } else if (!strcmp(argv[0], "runapp")) {
        tx_line(jl_run_app() ? "OK" : "ERR no-loader");
    } else if (!strcmp(argv[0], "wsec") && argc == 3) {
        if (!g7p_host_uboot_ready()) {
            tx_line("ERR no-uboot");
        } else {
            do_write_sector(strtoul(argv[1], NULL, 0), strtoul(argv[2], NULL, 16));
        }
    } else if (!strcmp(argv[0], "ldr") && argc == 4) {
        do_ldr(strtoul(argv[1], NULL, 0), strtoul(argv[2], NULL, 0),
               strtoul(argv[3], NULL, 16));
    } else if (!strcmp(argv[0], "memw") && argc == 4) {
        if (!g7p_host_uboot_ready()) {
            tx_line("ERR no-uboot");
        } else {
            do_memw(strtoul(argv[1], NULL, 0), strtoul(argv[2], NULL, 0),
                    strtoul(argv[3], NULL, 16));
        }
    } else if (!strcmp(argv[0], "memr") && argc == 3) {
        if (!g7p_host_uboot_ready()) {
            tx_line("ERR no-uboot");
        } else {
            do_memr(strtoul(argv[1], NULL, 0), strtoul(argv[2], NULL, 0));
        }
    } else if (!strcmp(argv[0], "jump") && argc == 3) {
        if (!g7p_host_uboot_ready()) {
            tx_line("ERR no-uboot");
        } else {
            do_jump(strtoul(argv[1], NULL, 0), strtoul(argv[2], NULL, 0));
        }
    } else {
        tx_line("ERR unknown");
    }
    __dmb();
    core1_busy = false;
}
