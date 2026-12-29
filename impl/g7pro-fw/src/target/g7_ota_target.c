/* Two-slot firmware update over the CDC console (include/g7_ota.h, notes/27).
 *
 *   ota status                    running slot, both slot headers
 *   ota begin <total> <crc32>     start; target = the other slot
 *   ota w <off> <len> <crc32>     announce one sector (len <= 4096), then
 *   ota d <base64>                 its bytes, <= 56 chars (42 bytes) per line
 *   ota end                       verify the whole slot
 *   ota commit                    hold View+Menu 2 s on the controller ->
 *                                 header written, old header zeroed, reboot
 *   ota abort
 *   ota rd <addr> <len>           raw flash read (hex, <= 64 bytes)
 * Numbers are hex.  Replies start with "ota: ".
 *
 * Flash access uses the SDK norflash routines (cpu.a vm.c, RAM-resident,
 * IRQs off while the flash is busy).  The firmware's FLASH_WRITE traps stay in
 * place for everything else; this file calls the real routines directly and
 * guards every erase/program address itself, on top of the core's guard. */
#include <stdint.h>

#include "g7_input.h"
#include "g7_log.h"
#include "g7_ota.h"

typedef uint8_t u8;
typedef uint32_t u32;

extern int norflash_open(const char *name, void **device, void *arg);
extern int norflash_ioctl(void *device, u32 cmd, u32 arg);
extern int norflash_origin_read(u8 *buf, u32 offset, u32 len);
extern int __real_norflash_erase(u32 cmd, u32 addr);
extern int __real_norflash_write(void *device, void *buf, u32 len, u32 offset);
extern u32 boot_info_get_sfc_base_addr(void);
extern unsigned long jiffies_msec(void);
extern void p33_soft_reset(void);
extern void os_time_dly(int ticks);
extern uint32_t g7_app_buttons(void);

#define NORFLASH_ERASE_SECTOR  200u   /* 4 KiB, command 0x20 */
#define NORFLASH_GET_ID        100u
#define NORFLASH_GET_CAPACITY  103u

/* Physical-compensation register (notes/16): confirm hold and windows. */
#define OTA_CONFIRM_HOLD_MS    2000u
#define OTA_CONFIRM_WINDOW_MS  30000u
#define OTA_RX_TIMEOUT_MS      3000u
#define OTA_REBOOT_DELAY_MS    800u
/* Long flash work runs in the log task (prio 5); app_core alone feeds the 4 s
 * watchdog, so yield a tick at least this often (`ota end` reads back the
 * whole slot: several seconds). */
#define OTA_YIELD_MS           50u
#define OTA_CONFIRM_MASK       (G7_BIT(G7_BTN_VIEW) | G7_BIT(G7_BTN_MENU))

static g7_ota_t s_ota;
static int s_flash_ready;
static u32 s_flash_id, s_flash_cap;
static u8 s_buf[G7_OTA_SECTOR];
static u32 s_need, s_have, s_off, s_crc, s_rx_ms;
static u32 s_confirm_until, s_hold_since, s_reboot_at;

static u32 now_ms(void) { return (u32)jiffies_msec(); }

static u32 s_yield_ms;
static void yield_if_due(void)
{
    if (now_ms() - s_yield_ms >= OTA_YIELD_MS) {
        os_time_dly(1);
        s_yield_ms = now_ms();
    }
}

/* ---- flash HAL with its own guard ------------------------------------- */
static int hal_read(void *ctx, u32 addr, u8 *buf, u32 len)
{
    (void)ctx;
    if (len == 0 || addr >= 0x100000u || len > 0x100000u - addr) {
        return -1;
    }
    norflash_origin_read(buf, addr, len);
    yield_if_due();
    return 0;
}

static int hal_erase(void *ctx, u32 addr)
{
    (void)ctx;
    if ((addr & (G7_OTA_SECTOR - 1u)) ||
        !g7_ota_range_ok(s_ota.running, addr, G7_OTA_SECTOR)) {
        g7_log("ota: REFUSED erase %x", (unsigned)addr);
        return -1;
    }
    return __real_norflash_erase(NORFLASH_ERASE_SECTOR, addr) == 0 ? 0 : -1;
}

static int hal_program(void *ctx, u32 addr, const u8 *buf, u32 len)
{
    (void)ctx;
    int ok = g7_ota_range_ok(s_ota.running, addr, len);
    if (!ok && addr == s_ota.running && len == G7_OTA_HDR &&
        s_ota.state == G7_OTA_VERIFIED) {
        ok = 1;                             /* zeroing the running header */
        for (u32 i = 0; i < len; i++) {
            ok &= buf[i] == 0;
        }
    }
    if (!ok) {
        g7_log("ota: REFUSED program %x+%x", (unsigned)addr, (unsigned)len);
        return -1;
    }
    return __real_norflash_write(0, (void *)buf, len, addr) == (int)len ? 0 : -1;
}

static const g7_ota_flash_t s_flash = { hal_read, hal_erase, hal_program, 0 };

/* The SDK's own norflash bring-up (as stock does at boot): mutex, chip-select
 * variant, flash id and capacity (norflash_write refuses past capacity). */
static int flash_ready(void)
{
    if (!s_flash_ready) {
        void *dev = 0;
        norflash_open(0, &dev, 0);
        norflash_ioctl(dev, NORFLASH_GET_ID, (u32)(uintptr_t)&s_flash_id);
        norflash_ioctl(dev, NORFLASH_GET_CAPACITY, (u32)(uintptr_t)&s_flash_cap);
        s_flash_ready = s_flash_cap == 0x100000u;
    }
    return s_flash_ready;
}

static u32 running_slot(void)
{
    return boot_info_get_sfc_base_addr() - G7_OTA_HDR;
}

/* ---- console ------------------------------------------------------------ */
static int parse_hex(const char **pp, u32 *out)
{
    const char *p = *pp;
    while (*p == ' ') {
        p++;
    }
    u32 v = 0;
    int n = 0;
    for (;; p++, n++) {
        char c = *p;
        int d = (c >= '0' && c <= '9') ? c - '0' :
                (c >= 'a' && c <= 'f') ? c - 'a' + 10 :
                (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
        if (d < 0) {
            break;
        }
        v = (v << 4) | (u32)d;
    }
    *pp = p;
    *out = v;
    return n > 0 && n <= 8;
}

static void slot_line(const char *name, u32 addr, u32 running)
{
    u8 raw[G7_OTA_HDR];
    g7_ota_hdr_t h;
    hal_read(0, addr, raw, sizeof raw);
    if (g7_ota_hdr_parse(raw, &h)) {
        g7_log("ota: slot %s %x valid version=%u size=%x enc_crc=%04x%s", name,
               (unsigned)addr, (unsigned)h.version, (unsigned)h.size,
               (unsigned)h.enc_crc, addr == running ? " (running)" : "");
    } else {
        g7_log("ota: slot %s %x invalid head=%02x%02x%02x%02x%s", name,
               (unsigned)addr, raw[0], raw[1], raw[2], raw[3],
               addr == running ? " (running)" : "");
    }
}

static void cmd_status(void)
{
    u32 run = running_slot();
    g7_log("ota: running %x state=%d next=%x total=%x", (unsigned)run,
           s_ota.state, (unsigned)s_ota.next, (unsigned)s_ota.total);
    int ready = flash_ready();
    /* Every status shows it: the web flasher checks it is the controller (cd7114). */
    g7_log("ota: flash id=%06x capacity=%x", (unsigned)s_flash_id, (unsigned)s_flash_cap);
    if (!ready) {
        g7_log("ota: flash not ready");
        return;
    }
    slot_line("A", G7_OTA_SLOT_A, run);
    slot_line("B", G7_OTA_SLOT_B, run);
}

static void cmd_begin(const char *a)
{
    u32 total, crc;
    if (!parse_hex(&a, &total) || !parse_hex(&a, &crc)) {
        g7_log("ota: usage: ota begin <total> <crc32>");
        return;
    }
    if (!flash_ready()) {
        g7_log("ota: begin ERR flash");
        return;
    }
    u32 run = running_slot();
    u8 raw[G7_OTA_HDR];
    g7_ota_hdr_t h;
    hal_read(0, run, raw, sizeof raw);
    if (!g7_ota_hdr_parse(raw, &h)) {
        g7_log("ota: begin ERR running header %x not valid (reboot first)", (unsigned)run);
        return;
    }
    s_need = 0;
    s_confirm_until = 0;
    int rc = g7_ota_begin(&s_ota, run, h.version, total, crc);
    if (rc) {
        g7_log("ota: begin ERR %d", rc);
        return;
    }
    g7_log("ota: begin ok target=%x total=%x version=%u", (unsigned)s_ota.target,
           (unsigned)total, (unsigned)s_ota.new_version);
}

static void cmd_w(const char *a)
{
    u32 off, len, crc;
    if (!parse_hex(&a, &off) || !parse_hex(&a, &len) || !parse_hex(&a, &crc) ||
        len == 0 || len > sizeof s_buf) {
        g7_log("ota: w ERR args");
        return;
    }
    s_off = off;
    s_crc = crc;
    s_have = 0;
    s_need = len;
    s_rx_ms = now_ms();
    g7_log("ota: d 0");             /* ready for the first data line */
}

static void chunk_done(void)
{
    if (g7_ota_crc32(0, s_buf, s_have) != s_crc) {
        g7_log("ota: w %x ERR crc", (unsigned)s_off);   /* resend the same chunk */
        return;
    }
    int rc = g7_ota_chunk(&s_ota, &s_flash, s_off, s_buf, s_have);
    if (rc) {
        g7_log("ota: w %x ERR %d", (unsigned)s_off, rc);
    } else {
        g7_log("ota: w %x ok", (unsigned)s_off);
    }
}

/* `ota d <base64>`: chunk data, 42 bytes per 56-char line so every command
 * line fits one 64-byte USB packet (the console's normal line path). */
static int b64v(char c)
{
    return (c >= 'A' && c <= 'Z') ? c - 'A' : (c >= 'a' && c <= 'z') ? c - 'a' + 26 :
           (c >= '0' && c <= '9') ? c - '0' + 52 : c == '+' ? 62 : c == '/' ? 63 : -1;
}

static void cmd_d(const char *a)
{
    if (!s_need) {
        return;                     /* not expecting data (error already sent) */
    }
    while (*a == ' ') {
        a++;
    }
    u32 acc = 0;
    int bits = 0;
    for (; *a && *a != '='; a++) {
        int v = b64v(*a);
        if (v < 0) {
            s_need = 0;
            g7_log("ota: w %x ERR base64", (unsigned)s_off);
            return;
        }
        acc = (acc << 6) | (u32)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (!s_need) {
                g7_log("ota: w %x ERR overrun", (unsigned)s_off);
                return;
            }
            s_buf[s_have++] = (u8)(acc >> bits);
            s_need--;
        }
    }
    s_rx_ms = now_ms();
    if (!s_need) {
        chunk_done();
    } else {
        /* Ack each line: the host sends the next one only then.  Streamed
         * lines (and any line after a full 64-byte packet) jam the CDC
         * receive until the console's jam healer drops a packet (usbdiag
         * kind 3, rxcsr 0003, rxcount 0; notes/27). */
        g7_log("ota: d %x", (unsigned)s_have);
    }
}

static void cmd_rd(const char *a)
{
    u32 addr, len;
    if (!parse_hex(&a, &addr) || !parse_hex(&a, &len) || len == 0 || len > 64 ||
        !flash_ready()) {
        g7_log("ota: rd ERR");
        return;
    }
    u8 b[64];
    if (hal_read(0, addr, b, len)) {
        g7_log("ota: rd ERR range");
        return;
    }
    for (u32 i = 0; i < len; i += 16) {
        char line[64];
        u32 k = 0;
        for (u32 j = i; j < len && j < i + 16; j++) {
            static const char hx[] = "0123456789abcdef";
            line[k++] = hx[b[j] >> 4];
            line[k++] = hx[b[j] & 15];
        }
        line[k] = '\0';
        g7_log("ota: rd %x %s", (unsigned)(addr + i), line);
    }
}

void g7_ota_console(const char *args)
{
    const char *a = args;
    while (*a == ' ') {
        a++;
    }
#define IS(s, n) (a[0] == s[0] && __builtin_memcmp(a, s, n) == 0 && (a[n] == ' ' || a[n] == '\0'))
    if (*a == '\0' || IS("status", 6)) {
        cmd_status();
    } else if (IS("begin", 5)) {
        cmd_begin(a + 5);
    } else if (IS("w", 1)) {
        cmd_w(a + 1);
    } else if (IS("d", 1)) {
        cmd_d(a + 1);
    } else if (IS("end", 3)) {
        u32 t0 = now_ms();
        int rc = g7_ota_finish(&s_ota, &s_flash);
        if (rc) {
            g7_log("ota: end ERR %d", rc);
        } else {
            g7_log("ota: end ok verified target=%x version=%u (%u ms)", (unsigned)s_ota.target,
                   (unsigned)s_ota.new_version, (unsigned)(now_ms() - t0));
        }
    } else if (IS("commit", 6)) {
        if (s_ota.state != G7_OTA_VERIFIED) {
            g7_log("ota: commit ERR not verified");
            return;
        }
        s_confirm_until = now_ms() + OTA_CONFIRM_WINDOW_MS;
        s_hold_since = 0;
        g7_log("ota: confirm: hold View+Menu for 2 s on the controller (30 s)");
    } else if (IS("abort", 5)) {
        g7_ota_abort(&s_ota);
        s_need = 0;
        s_confirm_until = 0;
        g7_log("ota: aborted");
    } else if (IS("rd", 2)) {
        cmd_rd(a + 2);
    } else {
        g7_log("ota: usage: ota [status|begin|w|end|commit|abort|rd]");
    }
#undef IS
}

/* Log task, every tick: receive timeout, commit confirmation, reboot. */
void g7_ota_poll(void)
{
    u32 now = now_ms();
    if (s_need && now - s_rx_ms > OTA_RX_TIMEOUT_MS) {
        g7_log("ota: w %x ERR timeout (%u of %u bytes)", (unsigned)s_off,
               (unsigned)s_have, (unsigned)(s_have + s_need));
        s_need = 0;
    }
    if (s_reboot_at && (int32_t)(now - s_reboot_at) >= 0) {
        p33_soft_reset();
    }
    if (!s_confirm_until) {
        return;
    }
    if ((int32_t)(now - s_confirm_until) >= 0) {
        s_confirm_until = 0;
        g7_log("ota: confirm timed out (send ota commit again)");
        return;
    }
    if ((g7_app_buttons() & OTA_CONFIRM_MASK) != OTA_CONFIRM_MASK) {
        s_hold_since = 0;
        return;
    }
    if (!s_hold_since) {
        s_hold_since = now ? now : 1u;
        return;
    }
    if (now - s_hold_since < OTA_CONFIRM_HOLD_MS) {
        return;
    }
    s_confirm_until = 0;
    int rc = g7_ota_commit(&s_ota, &s_flash);
    if (rc) {
        g7_log("ota: commit ERR %d", rc);
        return;
    }
    g7_log("ota: commit ok slot=%x version=%u, rebooting", (unsigned)s_ota.target,
           (unsigned)s_ota.new_version);
    s_reboot_at = now + OTA_REBOOT_DELAY_MS;
}
