/* USB CDC debug log for the G7 Pro Stage-1 bring-up image.
 *
 * A 4 KiB ring of timestamped lines plus a small command console, modelled on
 * c2-open-firmware's gp_log.c (Apache-2.0) and adapted to this clean-room
 * target (no SDK headers in target CFLAGS; syscalls declared locally).
 *
 * Lines are queued even before the host opens the CDC port.  The log task
 * checks g7_usb_port_open() before any USB register access, so the emulator
 * (where no host ever raises DTR) never enters unmodeled USB MMIO.
 *
 * Commands (terminated by CR/LF):
 *   help
 *   boot                      -> reset into MaskROM USB UBOOT
 *   reset                     -> p33 soft reset
 *   eeprom                    -> dump the whole 24C64 into g7_eeprom_dump_buf
 *   eedump <addr> <len>       -> bounded EEPROM hex dump (max 256 B, 16 B/line)
 *   dump <addr> <len>         -> bounded RAM/flash hex dump (max 256 B, 16 B/line)
 *   pins                      -> raw PORTA..D and P33 PR register dump
 *   keys                      -> last raw scan snapshot/decoded masks
 *   pa1 <0|1> / pa13 <0|1>    -> drive PORTA bit 1/13 and report inputs
 *   bt                        -> Bluetooth Classic transport status
 *   hidtest <rid>             -> ~200 ms test input on report ID 1/2/3/9
 */
#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>
#include "g7_log.h"
#include "g7_boot.h"
#include "g7_bt.h"
#include "g7_eeprom.h"
#include "g7_usb.h"

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;

/* SDK/runtime entry points (fw-AC63_BT_SDK system.a/cpu.a).  Target CFLAGS
 * omit SDK headers, so declare the few functions used here. */
extern int snprintf(char *buf, unsigned long size, const char *fmt, ...);
extern int vsnprintf(char *buf, unsigned long size, const char *fmt,
                     __builtin_va_list ap);
extern unsigned long jiffies_msec(void);
extern u16 sys_timer_add(void *priv, void (*func)(void *priv), u32 msec);
extern int os_task_create(void (*task)(void *p_arg), void *p_arg, u8 prio,
                          u32 stksize, int qsize, const char *name);
extern void os_time_dly(int ticks);
extern void p33_soft_reset(void);
extern void local_irq_disable(void);
extern void local_irq_enable(void);

#define G7_LOG_MASK  (G7_LOG_SIZE - 1u)
#define G7_LOG_FLUSH_MS 20u
#define G7_LOG_STACK_WORDS 384u

u8 g7_log_ring[G7_LOG_SIZE];
volatile u32 g7_log_head;
volatile u32 g7_log_tail;
volatile u32 g7_log_dropped;
volatile u32 g7_log_task_created;
volatile u32 g7_log_task_rc;
volatile u32 g7_log_task_ticks;
volatile u32 g7_log_flush_calls;
volatile u32 g7_log_rx;

static u32 g7_strlen(const char *s)
{
    u32 n = 0;
    while (s[n] != '\0') {
        n++;
    }
    return n;
}

static int g7_strcmp(const char *a, const char *b)
{
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return (int)(u8)*a - (int)(u8)*b;
}

static int g7_strncmp(const char *a, const char *b, u32 n)
{
    while (n > 0) {
        if (*a != *b || *a == '\0') {
            return (int)(u8)*a - (int)(u8)*b;
        }
        a++;
        b++;
        n--;
    }
    return 0;
}

void g7_log(const char *fmt, ...)
{
    char line[G7_LOG_LINE];
    unsigned long ms = jiffies_msec();
    int n = snprintf(line, sizeof(line), "%5u.%03u ",
                     (unsigned)(ms / 1000u), (unsigned)(ms % 1000u));
    if (n < 0) {
        n = 0;
    }
    if ((u32)n > sizeof(line) - 3u) {
        n = (int)(sizeof(line) - 3u);
    }

    va_list ap;
    va_start(ap, fmt);
    (void)vsnprintf(line + n, sizeof(line) - (u32)n - 2u, fmt, ap);
    va_end(ap);

    u32 len = g7_strlen(line);
    if (len > sizeof(line) - 2u) {
        len = sizeof(line) - 2u;
    }
    while (len > 0u && (line[len - 1u] == '\n' || line[len - 1u] == '\r')) {
        len--;
    }
    line[len++] = '\r';
    line[len++] = '\n';

    local_irq_disable();
    if (g7_log_head - g7_log_tail + len > G7_LOG_SIZE) {
        /* Ring full: drop whole oldest lines to make room for this one. */
        while (g7_log_head - g7_log_tail + len > G7_LOG_SIZE) {
            while (g7_log_tail != g7_log_head &&
                   g7_log_ring[g7_log_tail++ & G7_LOG_MASK] != '\n') {
            }
            g7_log_dropped++;
        }
    }
    for (u32 i = 0; i < len; i++) {
        g7_log_ring[(g7_log_head + i) & G7_LOG_MASK] = line[i];
    }
    g7_log_head += len;
    local_irq_enable();
}

/* ---- Host command console ------------------------------------------------ */
static int g7_hex_digit(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

static int g7_parse_hex(const char **pp, u32 *out)
{
    const char *p = *pp;
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        p += 2;
    }
    u32 v = 0;
    int any = 0;
    for (;;) {
        int d = g7_hex_digit(*p);
        if (d < 0) {
            break;
        }
        if (v & 0xF0000000u) {
            return 0; /* overflow / silly input */
        }
        v = (v << 4) | (u32)d;
        any++;
        p++;
    }
    if (!any) {
        return 0;
    }
    *pp = p;
    *out = v;
    return 1;
}

static void g7_log_hex_lines(const char *tag, u32 addr, const u8 *buf, u32 len)
{
    u32 off = 0;
    while (off < len) {
        u32 n = len - off;
        if (n > 16u) {
            n = 16u;
        }
        char hex[3 * 16 + 1];
        for (u32 i = 0; i < n; i++) {
            static const char hd[] = "0123456789abcdef";
            hex[3 * i] = hd[buf[off + i] >> 4];
            hex[3 * i + 1] = hd[buf[off + i] & 0x0Fu];
            hex[3 * i + 2] = ' ';
        }
        hex[3 * n - 1] = '\0';
        g7_log("%s %04x: %s", tag, (unsigned)(addr + off), hex);
        off += n;
    }
}

static void g7_log_eedump(const char *args)
{
    const char *p = args;
    u32 addr = 0;
    u32 len = 0;
    if (!g7_parse_hex(&p, &addr) || !g7_parse_hex(&p, &len)) {
        g7_log("eedump: usage: eedump <addr> <len>");
        return;
    }
    if (len == 0u) {
        g7_log("eedump: zero length");
        return;
    }
    if (g7_eeprom_present == 0u) {
        g7_log("eedump: no EEPROM (status=%u)", (unsigned)g7_eeprom_status);
        return;
    }
    if (addr >= G7_EEPROM_SIZE) {
        g7_log("eedump: addr %x outside 0..1fff", (unsigned)addr);
        return;
    }
    if (len > G7_EEPROM_SIZE - addr) {
        len = G7_EEPROM_SIZE - addr;
    }
    if (len > 256u) {
        len = 256u;
    }

    u8 buf[16];
    u32 off = 0;
    while (off < len) {
        u32 n = len - off;
        if (n > sizeof(buf)) {
            n = sizeof(buf);
        }
        int rc = g7_eeprom_read((u16)(addr + off), buf, (u16)n);
        if (rc != 0) {
            g7_log("eedump: read error rc=%d at %04x", rc,
                   (unsigned)(addr + off));
            return;
        }
        g7_log_hex_lines("ee", addr + off, buf, n);
        off += n;
    }
}

static void g7_log_dump_ram(const char *args)
{
    const char *p = args;
    u32 addr = 0;
    u32 len = 0;
    if (!g7_parse_hex(&p, &addr) || !g7_parse_hex(&p, &len)) {
        g7_log("dump: usage: dump <addr> <len>");
        return;
    }
    if (len == 0u) {
        g7_log("dump: zero length");
        return;
    }
    if (addr >= 0x200000u) {
        g7_log("dump: addr %x outside mapped space", (unsigned)addr);
        return;
    }
    if (len > 0x200000u - addr) {
        len = 0x200000u - addr;
    }
    if (len > 256u) {
        len = 256u;
    }
    u8 buf[16];
    u32 off = 0;
    while (off < len) {
        u32 n = len - off;
        if (n > sizeof(buf)) {
            n = sizeof(buf);
        }
        const volatile u8 *src = (const volatile u8 *)(uintptr_t)(addr + off);
        for (u32 i = 0; i < n; i++) {
            buf[i] = src[i];
        }
        g7_log_hex_lines("ram", addr + off, buf, n);
        off += n;
    }
}

extern u8 p33_rx_1byte(u16 addr);

static void g7_log_pins(void)
{
    static const char names[4] = { 'A', 'B', 'C', 'D' };
    for (u32 port = 0; port < 4u; port++) {
        const volatile u32 *p =
            (const volatile u32 *)(uintptr_t)(0x001E5000u + port * 0x40u);
        g7_log("io%c: out=%08x in=%08x dir=%08x die=%08x pu=%08x pd=%08x",
               names[port], (unsigned)p[0], (unsigned)p[1], (unsigned)p[2],
               (unsigned)p[3], (unsigned)p[4], (unsigned)p[5]);
    }
    g7_log("pr: in=%02x dir=%02x die=%02x pu=%02x pd=%02x",
           (unsigned)p33_rx_1byte(0x8098u), (unsigned)p33_rx_1byte(0x809Au),
           (unsigned)p33_rx_1byte(0x809Bu), (unsigned)p33_rx_1byte(0x809Cu),
           (unsigned)p33_rx_1byte(0x809Du));
}

extern volatile u32 g7_key1_raw;
extern volatile u32 g7_key2_raw;
extern volatile u32 g7_key1_changed;
extern volatile u32 g7_key1_logical;
extern volatile u32 g7_key_scan_count;
extern volatile u32 g7_scan_pre;
extern volatile u32 g7_scan_phases[5];
extern volatile u32 g7_scan_key2;

static void g7_log_keys(void)
{
    g7_log("keys: raw1=%08x raw2=%x chg=%08x log=%08x n=%u",
           (unsigned)g7_key1_raw, (unsigned)g7_key2_raw,
           (unsigned)g7_key1_changed, (unsigned)g7_key1_logical,
           (unsigned)g7_key_scan_count);
    g7_log("scan: pre=%04x p0=%04x p1=%04x p2=%04x p3=%04x p4=%04x k2=%04x",
           (unsigned)g7_scan_pre, (unsigned)g7_scan_phases[0],
           (unsigned)g7_scan_phases[1], (unsigned)g7_scan_phases[2],
           (unsigned)g7_scan_phases[3], (unsigned)g7_scan_phases[4],
           (unsigned)g7_scan_key2);
}

static void g7_log_pa1(const char *args)
{
    const char *p = args;
    u32 v = 0;
    if (!g7_parse_hex(&p, &v) || v > 1u) {
        g7_log("pa1: usage: pa1 <0|1>");
        return;
    }
    volatile u32 *porta = (volatile u32 *)0x001E5000u;
    if (v) {
        porta[0] |= 0x2u;
    } else {
        porta[0] &= ~0x2u;
    }
    g7_log("pa1: set=%u out=%08x in=%08x dir=%08x die=%08x",
           (unsigned)v, (unsigned)porta[0], (unsigned)porta[1],
           (unsigned)porta[2], (unsigned)porta[3]);
}

static void g7_log_pa13(const char *args)
{
    const char *p = args;
    u32 v = 0;
    if (!g7_parse_hex(&p, &v) || v > 1u) {
        g7_log("pa13: usage: pa13 <0|1>");
        return;
    }
    volatile u32 *porta = (volatile u32 *)0x001E5000u;
    if (v) {
        porta[0] |= 0x2000u;
    } else {
        porta[0] &= ~0x2000u;
    }
    g7_log("pa13: set=%u out=%08x in=%08x dir=%08x die=%08x",
           (unsigned)v, (unsigned)porta[0], (unsigned)porta[1],
           (unsigned)porta[2], (unsigned)porta[3]);
}

static void g7_log_command(char *cmd)
{
    char *c = cmd;
    while (*c == ' ' || *c == '\t') {
        c++;
    }
    if (*c == '\0') {
        return;
    }
    if (g7_strcmp(c, "help") == 0) {
        g7_log("cmds: help boot reset pins keys eeprom eedump dump");
        g7_log("cmds: reprobe iicdiag pa1 <0|1> pa13 <0|1>");
        g7_log("cmds: bt | hidtest <rid>");
    } else if (g7_strcmp(c, "boot") == 0) {
        g7_log("cmd: entering UBOOT");
        g7_request_isp(G7_ISP_REASON_BOOT_CMD);
    } else if (g7_strcmp(c, "reset") == 0) {
        g7_log("cmd: reset");
        p33_soft_reset();
    } else if (g7_strcmp(c, "eeprom") == 0) {
        int rc = g7_eeprom_dump_all();
        g7_log("eeprom: rc=%d ok=%u len=%u status=%u", rc,
               (unsigned)g7_eeprom_dump_ok, (unsigned)g7_eeprom_dump_len,
               (unsigned)g7_eeprom_status);
    } else if (g7_strcmp(c, "pins") == 0) {
        g7_log_pins();
    } else if (g7_strcmp(c, "keys") == 0) {
        g7_log_keys();
    } else if (g7_strcmp(c, "reprobe") == 0) {
        g7_eeprom_boot_read();
        g7_log("reprobe: status=%u init_rc=%u present=%u timeouts=%u",
               (unsigned)g7_eeprom_status, (unsigned)g7_eeprom_init_rc,
               (unsigned)g7_eeprom_present, (unsigned)g7_iic_timeouts);
        g7_log("reprobe: sensor=%02x %02x %02x sentinel=%u",
               (unsigned)g7_eeprom_sensor[0], (unsigned)g7_eeprom_sensor[1],
               (unsigned)g7_eeprom_sensor[2],
               (unsigned)g7_eeprom_sensor_sentinel);
    } else if (g7_strcmp(c, "iicdiag") == 0) {
        g7_iic_diag();
    } else if (g7_strncmp(c, "pa1", 3) == 0 &&
               (c[3] == ' ' || c[3] == '\t' || c[3] == '\0')) {
        g7_log_pa1(c + 3);
    } else if (g7_strncmp(c, "pa13", 4) == 0 &&
               (c[4] == ' ' || c[4] == '\t' || c[4] == '\0')) {
        g7_log_pa13(c + 4);
    } else if (g7_strncmp(c, "eedump", 6) == 0 &&
               (c[6] == ' ' || c[6] == '\t' || c[6] == '\0')) {
        g7_log_eedump(c + 6);
    } else if (g7_strncmp(c, "dump", 4) == 0 &&
               (c[4] == ' ' || c[4] == '\t' || c[4] == '\0')) {
        g7_log_dump_ram(c + 4);
    } else if ((g7_strncmp(c, "bt", 2) == 0 &&
                (c[2] == ' ' || c[2] == '\t' || c[2] == '\0')) ||
               (g7_strncmp(c, "hidtest", 7) == 0 &&
                (c[7] == ' ' || c[7] == '\t' || c[7] == '\0'))) {
        g7_bt_console_cmd(c);
    } else {
        g7_log("cmd: unknown \"%s\" (try help)", c);
    }
}

static void g7_log_read_commands(void)
{
    static char cmd[112];
    static u32 len;
    u8 buf[64];

    g7_log_rx = 0;
    /* The OUT endpoint is double-buffered and one read takes one packet:
     * drain up to 4 packets so queued lines are not stuck behind one. */
    for (int k = 0; k < 4; k++) {
        u32 n = g7_usb_read(buf, sizeof(buf));
        if (!n) {
            break;
        }
        for (u32 i = 0; i < n; i++) {
            char ch = (char)buf[i];
            if (ch == '\r' || ch == '\n') {
                cmd[len] = '\0';
                len = 0;
                g7_log_command(cmd);
            } else if (len < sizeof(cmd) - 1u) {
                cmd[len++] = ch;
            }
        }
    }
}

/* ---- Flushing to the CDC port -------------------------------------------- */
static void g7_log_cdc_rx(void)
{
    g7_log_rx = 1;
}

static void g7_log_flush(void *priv)
{
    (void)priv;
    g7_log_flush_calls++;

    /* Never touch USB registers until the host has opened the port. */
    if (!g7_usb_port_open()) {
        return;
    }

    static u32 rx_poll;
    if (g7_log_rx || ++rx_poll >= 10u) {
        rx_poll = 0;
        g7_log_read_commands();
    }

    for (int k = 0; k < 2; k++) {   /* at most 128 B per call (prio 5 task) */
        u8 chunk[64];
        u32 tail;
        u32 n;
        local_irq_disable();
        tail = g7_log_tail;
        n = g7_log_head - tail;
        if (n > sizeof(chunk)) {
            n = sizeof(chunk);
        }
        for (u32 i = 0; i < n; i++) {
            chunk[i] = g7_log_ring[(tail + i) & G7_LOG_MASK];
        }
        local_irq_enable();
        if (!n) {
            /* All sent (port open): report dropped lines once. */
            static u32 dropped_said;
            if (g7_log_dropped != dropped_said) {
                g7_log("(log: %u older lines dropped, ring full)",
                       (unsigned)(g7_log_dropped - dropped_said));
                dropped_said = g7_log_dropped;
            }
            return;
        }
        if (!g7_usb_tx_ready()) {
            return; /* last packet not collected yet: keep ours */
        }
        u32 sent = g7_usb_write(chunk, n);
        if (!sent) {
            return; /* port closed or busy */
        }
        local_irq_disable();
        if (g7_log_tail == tail) { /* else the writer dropped lines meanwhile */
            g7_log_tail = tail + sent;
        }
        local_irq_enable();
    }
}

static void g7_log_task(void *priv)
{
    (void)priv;
    for (;;) {
        g7_log_task_ticks++;
        g7_log_flush(NULL);
        os_time_dly(1);
    }
}

void g7_log_init(void)
{
    g7_usb_attach_cdc_rx(g7_log_cdc_rx);
    int rc = os_task_create(g7_log_task, NULL, 5, G7_LOG_STACK_WORDS, 0,
                            "g7_log");
    g7_log_task_rc = (u32)rc;
    if (rc != 0) {
        g7_log_task_created = 0u;
        (void)sys_timer_add(NULL, g7_log_flush, G7_LOG_FLUSH_MS);
        g7_log("log: no task (rc=%d), flushing from sys_timer", rc);
    } else {
        g7_log_task_created = 1u;
    }
}
