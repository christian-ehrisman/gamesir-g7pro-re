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
 *   btstart                   -> request g7_bt_start() from the app task
 *   bt                        -> Bluetooth Classic transport status
 *   hidtest <rid>             -> ~200 ms test input on report ID 1/2/3/9
 */
#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>
#include "g7_log.h"
#include "g7_power_target.h"
#include "g7_rumble_target.h"
#include "g7_boot.h"
#include "g7_bt.h"
#include "g7_adc.h"
#include "g7_trig_target.h"
#include "g7_stick_target.h"
#include "g7_led_target.h"
#include "g7_cfg_target.h"
#include "g7_eeprom.h"
#include "g7_imu_target.h"
#include "g7_usb.h"

static void g7_log_tstack(const char *name);
static void g7_log_usbdiag(void);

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
void g7_ota_console(const char *args);
void g7_ota_poll(void);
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

/* Console-health state (g7_log_watch / usbdiag), all RAM, survives a replug
 * (unplugging USB does not reset the MCU). */
volatile u32 g7_log_loop_ms;   /* log task heartbeat */
volatile u32 g7_log_wr_ms;     /* last CDC write that moved bytes */
volatile u32 g7_log_rd_ms;     /* last CDC read that returned bytes */
volatile u32 g7_log_txbusy;    /* consecutive flushes with bulk IN still full */
volatile u32 g7_log_txcsr;     /* IN CSR sampled when it was busy */
volatile u32 g7_log_rx_irqs;   /* CDC OUT interrupts (host sent a packet) */
volatile u32 g7_log_rx_reads;  /* reads that returned bytes */
volatile u32 g7_log_rx_heals;  /* stuck received packets released */
#define G7_JAM_MS     1500u    /* silence that counts as a jam */
#define G7_JAM_WORDS  12u
struct g7_jam {
    u32 kind;                  /* 1 = log task stalled, 2 = bulk IN stuck,
                                * 3 = received packet stuck (released) */
    u32 t0, dur, state, ctl_n, ctl_last, resets, txcsr, ring, ticks;
    u32 sp, nwords, words[G7_JAM_WORDS];
};
static struct g7_jam g7_jam_cur;
__attribute__((used)) struct g7_jam g7_jam_last;   /* emu-test reads kind, t0, dur */
static volatile u32 g7_jam_unreported;
volatile u32 g7_jam_count;     /* finished jams (emu-test expects 0) */
volatile u32 g7_jam_active;    /* kind of the jam in progress, 0 = none */
static u32 g7_task_code_words(const char *name, u32 *sp_out, u32 *out,
                              uint16_t *off_out, u32 max);
static void g7_jam_snap(struct g7_jam *j, u32 kind, u32 now);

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

/* `trig [pa6 0|1]`: hall-trigger ADC probe (HYPOTHESES #25/#26).  Prints a
 * 16-sample average of every stock ADC slot pin (ch6 PB3, ch9 PB10, chA PC4,
 * ch3 PA10, ch4 PA12) and the PA6 ("open pedestal power", stock 0x1e0827c)
 * output state; `pa6 <0|1>` drives PA6 first. Read-only otherwise. */
static void g7_log_trig(const char *args)
{
    volatile u32 *porta = (volatile u32 *)0x001E5000u;
    const char *p = args;
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    g7_adc_revive();
    if (g7_strncmp(p, "bench", 5) == 0 && p[5] == ' ' && p[6] == 'd') {
        /* `trig bench div`: 1000 conversions per trigger channel per clock
         * divider (start delay 0): time per conversion, mean, min..max.  Keep
         * both triggers released: the spread is the noise. */
        static const u8 dv[4] = {6u, 4u, 3u, 2u};
        static const u8 tch[2] = {0x6u, 0x9u};   /* PB3 = LT, PB10 = RT */
        for (int k = 0; k < 4; k++) {
            int mean[2], lo[2], hi[2];
            u32 us = 0;
            for (int c = 0; c < 2; c++) {
                u32 sum = 0, n = 0;
                lo[c] = 1023;
                hi[c] = 0;
                (void)g7_adc_conv(tch[c], 0u, dv[k]);
                u32 t0 = (u32)jiffies_msec();
                for (int i = 0; i < 1000; i++) {
                    int v = g7_adc_conv(tch[c], 0u, dv[k]);
                    if (v < 0) {
                        continue;
                    }
                    sum += (u32)v;
                    n++;
                    lo[c] = v < lo[c] ? v : lo[c];
                    hi[c] = v > hi[c] ? v : hi[c];
                }
                us += (u32)jiffies_msec() - t0;   /* 1000 conv: ms total = us each */
                mean[c] = n ? (int)(sum / n) : -1;
            }
            g7_log("trig bench div=%u: %u us/conv LT %d [%d..%d] RT %d [%d..%d]",
                   (unsigned)dv[k], (unsigned)(us / 2u), mean[0], lo[0], hi[0],
                   mean[1], lo[1], hi[1]);
        }
        return;
    }
    if (g7_strncmp(p, "div", 3) == 0) {
        /* `trig div [0-7]`: trigger-scan ADC clock divider (6 = SDK /96). */
        const char *q = p + 3;
        while (*q == ' ') {
            q++;
        }
        if (*q >= '0' && *q <= '7') {
            g7_adc_trig_div = (u32)(*q - '0');
        }
        g7_log("trig div %u", (unsigned)g7_adc_trig_div);
        return;
    }
    if (g7_strncmp(p, "bench", 5) == 0) {
        /* Conversion-time bench: 1000 conversions on PB3 per start delay. */
        static const u8 dl[3] = {0xFu, 0x4u, 0x0u};
        u32 keep = g7_adc_delay;
        for (int k = 0; k < 3; k++) {
            g7_adc_delay = dl[k];
            u32 t0 = (u32)jiffies_msec();
            int v = g7_adc_read_avg(0x6u, 1000u);
            u32 t1 = (u32)jiffies_msec();
            g7_log("trig bench: delay=%u 1000 conv %u ms avg=%d", (unsigned)dl[k],
                   (unsigned)(t1 - t0), v);
        }
        g7_adc_delay = keep;
        return;
    }
    if (g7_strncmp(p, "pa6", 3) == 0) {
        p += 3;
        u32 v = 0;
        if (!g7_parse_hex(&p, &v) || v > 1u) {
            g7_log("trig: usage: trig probe [pa6 <0|1>]");
            return;
        }
        if (v) {
            porta[0] |= 0x40u;
        } else {
            porta[0] &= ~0x40u;
        }
    }
    static const u8 ch[5] = {0x6u, 0x9u, 0xAu, 0x3u, 0x4u};
    int r[5];
    for (int i = 0; i < 5; i++) {
        r[i] = g7_adc_read_avg(ch[i], 16u);
    }
    g7_log("trig: pa6=%u PB3=%d PB10=%d PC4=%d PA10=%d PA12=%d to=%u",
           (unsigned)((porta[0] >> 6) & 1u), r[0], r[1], r[2], r[3], r[4],
           (unsigned)g7_adc_timeouts);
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
        g7_log("cmds: reprobe iicdiag | iic baud [n] (IMU I2C clock) | pa1 <0|1> pa13 <0|1>");
        g7_log("cmds: btstart [skipmask] | btauto [0|1] | btqos [slots] | bt | bt id [gamesir|vizier|3e] | btconn | bthost [auto|host|dongle] | btevlog [0|1] | btrs [0|1|lib] | hidtest <rid> | lq [reset|mon <s>] | ble [start|stop|bench|cbench 0|1|conn|table a b c d|appear hex] (G7_BLE)");
        g7_log("cmds: wdtest irq|block (watchdog self-test) | tstack <task> | eewguard | usbdiag | usbhid");
        g7_log("cmds: pwr [off|idle <min>|dly <0-15>] (battery, power-off)");
        g7_log("cmds: ota [status|begin <total> <crc32>|w <off> <len> <crc32>, d <base64>...|end|commit|abort|rd <addr> <len>] (two-slot update)");
        g7_log("cmds: rumble [off|id|<slot> <pct> [ms]|host L R LT RT|map L R LT RT]");
        g7_log("cmds: trig | trig hair <l|r> [0|1] | trig cal [next|abort|clear] | trig probe [pa6 <0|1>] | trig bench [div] | trig div [0-7]");
        g7_log("cmds: loop [0|2|4|6|8|reset|bench 0|1] (app loop period ms + profile)");
        g7_log("cmds: clk (sys/hsb/lsb/adc/uart/timer clocks, kHz)");
        g7_log("cmds: stick [reset|relearn|diag|trace|dump <ax> [from]|baud <div>|reopen|snap [ms]] led [off|all rrggbb|set|only <i> rrggbb|groups|n <k>|stock]");
    } else if (g7_strcmp(c, "boot") == 0) {
        g7_log("cmd: entering UBOOT");
        g7_request_isp(G7_ISP_REASON_BOOT_CMD);
    } else if (g7_strcmp(c, "wdtest irq") == 0 ||
               g7_strcmp(c, "wdtest block") == 0) {
        extern volatile u32 g7_wdtest;
        g7_log("wdtest: hanging app_core (%s); expect WDT reset in ~4 s",
               c + 7);
        g7_wdtest = (c[7] == 'i') ? 1u : 2u;
    } else if (g7_strncmp(c, "tstack ", 7) == 0) {
        g7_log_tstack(c + 7);
    } else if (g7_strcmp(c, "usbdiag") == 0) {
        g7_log_usbdiag();
    } else if (g7_strcmp(c, "usbhid") == 0) {
        g7_usb_hid_dump();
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
    } else if (g7_strncmp(c, "iic baud", 8) == 0) {
        g7_iic_baud_console(c + 8);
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
    } else if (g7_strncmp(c, "btstart", 7) == 0 &&
               (c[7] == ' ' || c[7] == '\t' || c[7] == '\0')) {
        const char *a = c + 7;
        u32 mask = G7_BT_SKIP_DEFAULT;   /* skip sdfile_init (idx 1) */
        (void)g7_parse_hex(&a, &mask);
        if (g7_bt_started) {
            g7_log("btstart: already started (step=0x%x)",
                   (unsigned)g7_bt_step);
        } else if (g7_bt_start_req) {
            g7_log("btstart: already pending (step=0x%x)",
                   (unsigned)g7_bt_step);
        } else {
            g7_bt_skip_mask = mask;
            g7_bt_start_req = 1u;
            g7_log("btstart: requested (step=0x%x skip=0x%x)",
                   (unsigned)g7_bt_step, (unsigned)mask);
        }
    } else if (g7_strncmp(c, "btauto", 6) == 0) {
        extern void g7_bt_auto_set(int on);
        extern int g7_bt_auto_enabled(void);
        const char *a = c + 6;
        while (*a == ' ') {
            a++;
        }
        if (*a == '0' || *a == '1') {
            g7_bt_auto_set(*a == '1');
        }
        g7_log("btauto: %s (kept across soft/WDT resets, power-off re-enables)",
               g7_bt_auto_enabled() ? "on" : "off");
    } else if (g7_strncmp(c, "btqos", 5) == 0) {
        /* BT experiment (CDC-gated, RAM only): ask the Mac (link master) for
         * a poll interval via LMP QoS at the next connection (notes/19). */
        extern void g7_bt_qos_set(unsigned slots);
        extern unsigned g7_bt_qos_get(void);
        const char *a = c + 5;
        unsigned n = 0;
        int have = 0;
        while (*a == ' ') {
            a++;
        }
        for (; *a >= '0' && *a <= '9'; a++) {
            n = n * 10u + (unsigned)(*a - '0');
            have = 1;
        }
        if (have) {
            g7_bt_qos_set(n);
        }
        g7_log("btqos: %u slots (%u us; 0 = off, 6..4096); applies at next connection",
               g7_bt_qos_get(), g7_bt_qos_get() * 625u);
    } else if (g7_strncmp(c, "eewguard", 8) == 0) {
        /* Write-guard self-test: every call must be refused (-2) before any
         * I2C traffic: stock sensor record, below region, straddling end. */
        static const u8 junk[32] = {0};
        int a = g7_eeprom_write_page(0x1840u, junk, 3u);    /* sensor record */
        int b = g7_eeprom_write_page(0x0BE0u, junk, 32u);   /* stock profiles */
        int e = g7_eeprom_write_page(0x1600u, junk, 32u);   /* factory cal */
        int f = g7_eeprom_write_page(0x1BE0u, junk, 32u);   /* BT data */
        int d = g7_eeprom_write_page(0x1FF0u, junk, 32u);   /* straddle */
        g7_log("eewguard: 1840=%d 0BE0=%d 1600=%d 1BE0=%d 1FF0+32=%d -> %s", a, b, e, f, d,
               (a == -2 && b == -2 && d == -2 && e == -2 && f == -2) ? "PASS" : "FAIL");
    } else if (g7_strncmp(c, "trig", 4) == 0 &&
               (c[4] == ' ' || c[4] == '\t' || c[4] == '\0')) {
        const char *a = c + 4;
        while (*a == ' ' || *a == '\t') {
            a++;
        }
        if (g7_strncmp(a, "probe", 5) == 0) {
            g7_log_trig(a + 5);
        } else if (g7_strncmp(a, "bench", 5) == 0 || g7_strncmp(a, "div", 3) == 0) {
            g7_log_trig(a);
        } else {
            g7_trig_console(a);
        }
    } else if (g7_strncmp(c, "stick", 5) == 0 &&
               (c[5] == ' ' || c[5] == '\t' || c[5] == '\0')) {
        const char *a = c + 5;
        while (*a == ' ' || *a == '\t') {
            a++;
        }
        g7_stick_console(a);
    } else if (g7_strncmp(c, "cfg", 3) == 0 &&
               (c[3] == ' ' || c[3] == '\t' || c[3] == '\0')) {
        g7_cfg_console(c + 3);
    } else if (g7_strncmp(c, "imu", 3) == 0 &&
               (c[3] == ' ' || c[3] == '\t' || c[3] == '\0')) {
        g7_imu_console(c + 3);
    } else if (g7_strncmp(c, "loop", 4) == 0 &&
               (c[4] == ' ' || c[4] == '\t' || c[4] == '\0')) {
        extern void g7_loop_console(const char *args);
        g7_loop_console(c + 4);
    } else if (g7_strcmp(c, "clk") == 0) {
        extern void g7_clk_log(void);
        g7_clk_log();
    } else if (g7_strncmp(c, "led", 3) == 0 &&
               (c[3] == ' ' || c[3] == '\t' || c[3] == '\0')) {
        g7_led_console(c + 3);
    } else if (g7_strncmp(c, "pwr", 3) == 0 &&
               (c[3] == ' ' || c[3] == '\t' || c[3] == '\0')) {
        g7_power_console(c + 3);
    } else if (g7_strncmp(c, "rumble", 6) == 0 &&
               (c[6] == ' ' || c[6] == '\t' || c[6] == '\0')) {
        g7_rumble_console(c + 6);
    } else if (g7_strncmp(c, "ota", 3) == 0 &&
               (c[3] == ' ' || c[3] == '\t' || c[3] == '\0')) {
        g7_ota_console(c + 3);
    } else if (g7_strncmp(c, "ble", 3) == 0 && (c[3] == ' ' || c[3] == '\0')) {
        /* LE test build (G7_BLE=1, g7_bt.c); a stub says so otherwise */
        extern int g7_ble_console_cmd(const char *cmd);
        g7_ble_console_cmd(c);
    } else if ((g7_strncmp(c, "bt", 2) == 0 &&
                (c[2] == ' ' || c[2] == '\t' || c[2] == '\0')) ||
               g7_strncmp(c, "btconn", 6) == 0 ||
               g7_strncmp(c, "bthost", 6) == 0 ||
               g7_strncmp(c, "btevlog", 7) == 0 ||
               g7_strncmp(c, "btrs", 4) == 0 ||
               (g7_strncmp(c, "lq", 2) == 0 && (c[2] == ' ' || c[2] == '\0')) ||
               (g7_strncmp(c, "hidtest", 7) == 0 &&
                (c[7] == ' ' || c[7] == '\t' || c[7] == '\0'))) {
        g7_bt_console_cmd(c);
    } else {
        g7_log("cmd: unknown \"%s\" (try help)", c);
    }
}

/* `tstack <task>`: blocked-task call chain.  FreeRTOS TCB word 0 is
 * pxTopOfStack (saved context); print every word above it that lies in code
 * (flash text, or .ram_code at its 0x02000000 alias / physical 0x0 copy).
 * Symbolize offline against build/g7pro.elf. */
extern void *xTaskGetHandle(const char *name);
extern char text_code_begin[], text_code_end[], _ram_code_end[];

/* Code addresses on a blocked task's saved stack, innermost first (and
 * their byte offsets above sp in off_out, if given).  Returns the count, 0
 * when the task or its saved sp is unknown (*sp_out is then 0 or the bad sp). */
static u32 g7_task_code_words(const char *name, u32 *sp_out, u32 *out,
                              uint16_t *off_out, u32 max)
{
    u32 *tcb = (u32 *)xTaskGetHandle(name);
    *sp_out = 0u;
    if (!tcb) {
        return 0u;
    }
    u32 sp = tcb[0];
    *sp_out = sp;
    if (sp < 0x1000u || sp >= 0x220000u || (sp & 3u)) {
        return 0u;
    }
    u32 tb = (u32)(uintptr_t)text_code_begin, te = (u32)(uintptr_t)text_code_end;
    u32 re = (u32)(uintptr_t)_ram_code_end;
    u32 n = 0;
    for (u32 off = 0; off < 0x600u && sp + off < 0x220000u && n < max; off += 4u) {
        u32 v = *(volatile u32 *)(uintptr_t)(sp + off);
        int code = (v >= tb && v < te) || (v >= 0x02000000u && v < re) ||
                   (v >= 0x100u && v < re - 0x02000000u);
        if (code) {
            if (off_out) {
                off_out[n] = (uint16_t)off;
            }
            out[n++] = v;
        }
    }
    return n;
}

static void g7_log_tstack(const char *name)
{
    while (*name == ' ') {
        name++;
    }
    if (!xTaskGetHandle(name)) {
        g7_log("tstack: no task \"%s\"", name);
        return;
    }
    u32 sp, w[32];
    uint16_t o[32];
    u32 n = g7_task_code_words(name, &sp, w, o, 32u);
    g7_log("tstack: %s sp=%08x", name, (unsigned)sp);
    for (u32 i = 0; i < n; i++) {
        g7_log("tstack: +%03x %08x", (unsigned)o[i], (unsigned)w[i]);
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
        g7_log_rd_ms = (u32)jiffies_msec();
        g7_log_rx_reads++;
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
    g7_log_rx_irqs++;
}

/* Receive-side jam (kind 3, seen 2026-12-24 after two-packet command lines):
 * the controller kept sending but read nothing more until a replug.  Once a
 * second while nothing has been read for G7_JAM_MS, look at the OUT CSR: a
 * packet flagged ready (RxPktRdy) that the SDK read keeps returning 0 for is
 * recorded and released, so the console recovers without a replug.  Log task
 * only (indexed CSR access). */
static void g7_log_rx_check(void)
{
    static u32 next_ms, stuck_since;
    u32 now = (u32)jiffies_msec();
    if (now - next_ms > 0x80000000u) {
        return;                     /* not due yet */
    }
    next_ms = now + 1000u;
    if (now - g7_log_rd_ms < G7_JAM_MS) {
        stuck_since = 0u;
        return;
    }
    u32 csr = g7_usb_rxcsr();
    if (!(csr & 1u)) {              /* nothing waiting: idle host */
        stuck_since = 0u;
        return;
    }
    if (!stuck_since) {
        stuck_since = now ? now : 1u;
        return;
    }
    if (now - stuck_since < G7_JAM_MS) {
        return;
    }
    struct g7_jam j;
    g7_jam_snap(&j, 3u, stuck_since);
    j.dur = now - stuck_since;
    j.txcsr = (g7_usb_rxcount() << 16) | (csr & 0xFFFFu);   /* rx count | rx csr */
    j.ticks = g7_log_rx_irqs;
    j.sp = g7_log_rx_reads;
    g7_usb_rx_release();
    g7_log_rx_heals++;
    stuck_since = 0u;
    local_irq_disable();
    g7_jam_last = j;
    g7_jam_count++;
    g7_jam_unreported = 1u;
    local_irq_enable();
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
        g7_log_rx_check();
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
            if (++g7_log_txbusy == 1u || (g7_log_txbusy & 63u) == 0u) {
                g7_log_txcsr = g7_usb_txcsr();
            }
            return; /* last packet not collected yet: keep ours */
        }
        g7_log_txbusy = 0u;
        u32 sent = g7_usb_write(chunk, n);
        if (!sent) {
            return; /* port closed or busy */
        }
        g7_log_wr_ms = (u32)jiffies_msec();
        local_irq_disable();
        if (g7_log_tail == tail) { /* else the writer dropped lines meanwhile */
            g7_log_tail = tail + sent;
        }
        local_irq_enable();
    }
}

/* ---- Console health monitor ----------------------------------------------
 * The console has gone silent (no replies, no log lines, commands not even
 * read) until a USB replug (notes/18).  app_core calls g7_log_watch() every
 * loop; it only reads RAM.  A jam is 1.5 s of:
 *   kind 1  the log task stopped looping (blocked or starved): its saved
 *           stack is captured for symbolizing against build/g7pro.elf;
 *   kind 2  host has the port open (DTR) and lines wait, but no CDC write
 *           moved bytes (bulk IN not collected).
 * Port closes/opens (bus resets, SET_CONTROL_LINE_STATE) are counted too.
 * The record is logged once output flows again; `usbdiag` shows it live. */
static void g7_jam_snap(struct g7_jam *j, u32 kind, u32 now)
{
    j->kind = kind;
    j->t0 = now;
    j->dur = 0u;
    j->state = g7_cdc_state();
    j->ctl_n = g7_cdc_ctl_n;
    j->ctl_last = g7_cdc_ctl_last;
    j->resets = g7_cdc_resets;
    j->txcsr = (g7_log_txbusy << 16) | (g7_log_txcsr & 0xFFFFu);
    j->ring = g7_log_head - g7_log_tail;
    j->ticks = g7_log_task_ticks;
    j->nwords = 0u;
    j->sp = 0u;
    if (kind == 1u) {
        j->nwords = g7_task_code_words("g7_log", &j->sp, j->words, NULL,
                                       G7_JAM_WORDS);
    }
}

static void g7_jam_report(const struct g7_jam *j, const char *tag)
{
    /* kind 1 = log task stalled, 2 = bulk IN stuck (lines <= 96 B) */
    g7_log("%s: kind=%u at=%u dur=%u st=%02x ctl=%u/%x rst=%u",
           tag, (unsigned)j->kind, (unsigned)j->t0, (unsigned)j->dur, (unsigned)j->state,
           (unsigned)j->ctl_n, (unsigned)j->ctl_last, (unsigned)j->resets);
    if (j->kind == 3u) {   /* txcsr = rxcount<<16 | rxcsr, ticks = irqs, sp = reads */
        g7_log("%s: rxcount=%u rxcsr=%04x rx irqs=%u reads=%u (released)", tag,
               (unsigned)(j->txcsr >> 16), (unsigned)(j->txcsr & 0xFFFFu),
               (unsigned)j->ticks, (unsigned)j->sp);
        return;
    }
    g7_log("%s: ring=%u txb=%u txcsr=%04x ticks=%u sp=%08x n=%u", tag,
           (unsigned)j->ring, (unsigned)(j->txcsr >> 16),
           (unsigned)(j->txcsr & 0xFFFFu), (unsigned)j->ticks, (unsigned)j->sp,
           (unsigned)j->nwords);
    for (u32 i = 0; i < j->nwords; i += 4u) {
        u32 w[4] = { 0, 0, 0, 0 };
        for (u32 k = 0; k < 4u && i + k < j->nwords; k++) {
            w[k] = j->words[i + k];
        }
        g7_log("%s: stack %08x %08x %08x %08x", tag, (unsigned)w[0],
               (unsigned)w[1], (unsigned)w[2], (unsigned)w[3]);
    }
}

void g7_log_watch(void)
{
    static u32 was_open, closed_ms, seen_ticks, ticks_ms;
    u32 now = (u32)jiffies_msec();
    /* Stall = the log task's loop counter did not move across watch calls
     * spanning G7_JAM_MS (one clock: app_core's), not two timestamps. */
    if (g7_log_task_ticks != seen_ticks || !ticks_ms) {
        seen_ticks = g7_log_task_ticks;
        ticks_ms = now ? now : 1u;
    }
    int open = g7_usb_port_open();          /* RAM only, no USB registers */
    u32 dtr = g7_cdc_ctl_last & 1u;
    u32 ring = g7_log_head - g7_log_tail;

    if (open && !was_open) {                /* (re)opened: restart the clocks */
        g7_log_wr_ms = now;
        if (closed_ms) {
            g7_log("usb: port open again after %u ms (ctl=%u resets=%u)",
                   (unsigned)(now - closed_ms), (unsigned)g7_cdc_ctl_n,
                   (unsigned)g7_cdc_resets);
        }
    } else if (!open && was_open) {
        closed_ms = now ? now : 1u;
    }
    was_open = (u32)open;

    u32 kind = 0u;
    if (g7_log_task_created && now - ticks_ms > G7_JAM_MS) {
        kind = 1u;
    } else if (open && dtr && ring && now - g7_log_wr_ms > G7_JAM_MS) {
        kind = 2u;
    }
    g7_jam_active = kind;
    if (kind && !g7_jam_cur.kind) {
        g7_jam_snap(&g7_jam_cur, kind, now);
    } else if (!kind && g7_jam_cur.kind) {
        g7_jam_cur.dur = now - g7_jam_cur.t0;
        g7_jam_last = g7_jam_cur;
        g7_jam_cur.kind = 0u;
        g7_jam_count++;
        g7_jam_unreported = 1u;
    }
    if (g7_jam_unreported && !kind && open) {
        g7_jam_unreported = 0u;
        g7_jam_report(&g7_jam_last, "usbjam");
    }
}

static void g7_log_usbdiag(void)
{
    u32 now = (u32)jiffies_msec();
    g7_log("usbdiag: state=%02x ctl=%u last=%x resets=%u ring=%u dropped=%u",
           (unsigned)g7_cdc_state(), (unsigned)g7_cdc_ctl_n,
           (unsigned)g7_cdc_ctl_last, (unsigned)g7_cdc_resets,
           (unsigned)(g7_log_head - g7_log_tail), (unsigned)g7_log_dropped);
    g7_log("usbdiag: age loop=%u wr=%u rd=%u txb=%u txcsr=%04x rxcsr=%04x",
           (unsigned)(now - g7_log_loop_ms), (unsigned)(now - g7_log_wr_ms),
           (unsigned)(now - g7_log_rd_ms), (unsigned)g7_log_txbusy,
           (unsigned)(g7_usb_txcsr() & 0xFFFFu),
           (unsigned)(g7_usb_rxcsr() & 0xFFFFu));
    g7_log("usbdiag: rx irqs=%u reads=%u heals=%u rxcount=%u",
           (unsigned)g7_log_rx_irqs, (unsigned)g7_log_rx_reads,
           (unsigned)g7_log_rx_heals, (unsigned)g7_usb_rxcount());
    g7_log("usbdiag: jams=%u%s", (unsigned)g7_jam_count,
           g7_jam_cur.kind ? " (one in progress)" : "");
    if (g7_jam_last.kind) {
        g7_jam_report(&g7_jam_last, "usbdiag");
    }
}

static void g7_log_task(void *priv)
{
    (void)priv;
    for (;;) {
        g7_log_task_ticks++;
        g7_log_loop_ms = (u32)jiffies_msec();
        g7_usb_service();       /* WIRED: re-enumerate with the gamepad (notes/24) */
        g7_usb_hid_poll();
        g7_imu_poll();
        g7_ota_poll();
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
