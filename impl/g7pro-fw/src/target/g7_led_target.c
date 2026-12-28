/* RGB LED chain on the target: SPI1 DO = PC5 (IOMAP CON1 bit4 = port 'B'),
 * WS2812 timing from the SDK's cpu/br23/led_spi.c and the GameSir C2 open
 * firmware's ws2812_spi.c (Apache-2.0).  Stock: notes/07 §4.7 (27-byte
 * table = 9 pixels, SPI1 CON @ 0x1e1d00, IRQ15 prio 3).
 *
 * Measured 2026-12-22 (notes/16): the chain is the 4-pixel Xbox-button ring
 * (0 TL, 1 TR, 2 BL, 3 BR), white on the "G" byte and amber on the "R" byte.
 * By default it shows status (src/core/g7_led.c render): calibration steps,
 * BT state, save / setting events.  Frames are sent only from the app_core
 * loop (g7_led_tick) when they change (plus a 1 s refresh), every wait
 * bounded.  Manual CDC `led` commands take over until `led auto`.  A frame is ~216 SPI bytes at
 * 8 MHz (~0.3 ms incl. the reset). */
#include <stdint.h>
#include "g7_led.h"
#include "g7_led_target.h"
#include "g7_log.h"
#include "g7_trig_target.h"

typedef uint32_t u32;
typedef uint8_t u8;

extern int clk_get(const char *name);
extern int gpio_set_pull_up(unsigned int gpio, int value);
extern int gpio_set_pull_down(unsigned int gpio, int value);
extern int gpio_set_die(unsigned int gpio, int value);
extern int gpio_set_direction(unsigned int gpio, unsigned int dir);
extern unsigned int gpio_write(unsigned int gpio, unsigned int value);

#define SPI1_BASE   0x001E1D00u     /* ls_base + map_adr(0x1d, 0) */
#define SPI1_REG(o) (*(volatile u32 *)(SPI1_BASE + (o)))
#define SPI1_CON    SPI1_REG(0x00u)
#define SPI1_BAUD   SPI1_REG(0x04u)
#define SPI1_ADR    SPI1_REG(0x0Cu)
#define SPI1_CNT    SPI1_REG(0x10u)
#define SPI_PND     (1u << 15)
#define SPI_CLRPND  (1u << 14)
#define IOMAP_CON1  (*(volatile u32 *)0x001E511Cu)   /* JL_IOMAP CON1 */
#define LED_DO      (2u * 16u + 5u)                  /* IO_PORTC_05 */

#define LED_DAT_HZ    8000000u
#define LED_STOCK_HZ  6700000u
#define LED_RESET_HZ  1000000u
#define LED_REFRESH_MS 1000u        /* resend the frame (cheap, self-heals glitches) */

static u8 g_frame[G7_LED_MAX][3];
static u8 g_buf[G7_LED_MAX * G7_LED_BYTES];
static u8 g_zero[16];
static u8 g_n = G7_LED_RING;     /* the chain is the 4-pixel ring */
static u8 g_auto = 1;            /* status patterns; manual commands clear it */
static g7_led_state_t g_st;
static u8 g_st_init;
static u8 g_init;
static u8 g_stock;                  /* 1: stock 0xFC/0xC0 @ 6.7 MHz */
static volatile u8 g_dirty;
static u32 g_last_ms;
static u32 g_sent, g_hangs;

/* A frame needs ~0.3 ms; 20000 polls is a few ms.  After LED_MAX_HANGS
 * timeouts the output is latched off (`led auto` or a manual command
 * re-arms it), so a dead SPI never costs the app_core loop again
 * (pi32emu does not model the SPI done flag: this path runs there). */
#define LED_WAIT_POLLS  20000u
#define LED_MAX_HANGS   2u
static u8 g_dead;
static u8 g_pwr;                    /* G7_LED_PWR_* */

static void spi_wait(void)
{
    for (u32 n = 0; n < LED_WAIT_POLLS; n++) {
        if (SPI1_CON & SPI_PND) {
            return;
        }
    }
    if (++g_hangs >= LED_MAX_HANGS && !g_dead) {
        g_dead = 1;
        g7_log("led: SPI1 not completing (%u timeouts), output off", (unsigned)g_hangs);
    }
}

static void spi_xfer(const u8 *p, u32 len, u32 hz)
{
    u32 lsb = (u32)clk_get("lsb");
    SPI1_BAUD = lsb / hz - 1u;
    SPI1_CON |= SPI_CLRPND;
    SPI1_ADR = (u32)p;
    SPI1_CNT = len;
    spi_wait();
    SPI1_CON |= SPI_CLRPND;
}

static void led_hw_init(void)
{
    IOMAP_CON1 |= (1u << 4);                     /* SPI1 on port 'B': DO = PC5 */
    (void)gpio_set_die(LED_DO, 1);
    (void)gpio_set_direction(LED_DO, 0u);
    (void)gpio_set_pull_up(LED_DO, 0);
    (void)gpio_set_pull_down(LED_DO, 0);
    (void)gpio_write(LED_DO, 0u);
    SPI1_CON = 0x4021u;                          /* SDK led_spi_init() */
    g_init = 1;
    g7_log("led: SPI1 up (PC5), lsb=%u Hz", (unsigned)clk_get("lsb"));
}

static void led_send(void)
{
    int len = g7_led_encode((const uint8_t (*)[3])g_frame, g_n, g_buf);
    if (g_stock) {
        for (int i = 0; i < len; i++) {
            g_buf[i] = (g_buf[i] == G7_LED_ONE) ? 0xFCu : 0xC0u;
        }
    }
    spi_xfer(g_zero, sizeof g_zero, LED_RESET_HZ);
    spi_xfer(g_buf, (u32)len, g_stock ? LED_STOCK_HZ : LED_DAT_HZ);
    g_sent++;
}

static void led_auto_frame(uint32_t now_ms, int bt)
{
    u8 px[G7_LED_RING][3];
    if (!g_st_init) {
        g7_led_state_init(&g_st);
        g_st_init = 1;
    }
    g_st.cal = (uint8_t)g7_trig_calibrating();
    g_st.bt = (uint8_t)bt;
    g_st.pwr = g_pwr;
    g7_led_render(&g_st, now_ms, px);
    for (int i = 0; i < G7_LED_MAX; i++) {
        for (int c = 0; c < 3; c++) {
            u8 v = i < G7_LED_RING ? px[i][c] : 0u;
            if (g_frame[i][c] != v) {
                g_frame[i][c] = v;
                g_dirty = 1;
            }
        }
    }
}

void g7_led_event_now(int ev, uint8_t mask, uint32_t now_ms)
{
    if (!g_st_init) {
        g7_led_state_init(&g_st);
        g_st_init = 1;
    }
    g7_led_event(&g_st, ev, mask, now_ms);
}

void __attribute__((noinline)) g7_led_tick(uint32_t now_ms, int bt)
{
    if (g_dead) {
        return;
    }
    if (g_auto) {
        led_auto_frame(now_ms, bt);
    }
    if (!g_dirty && !(g_init && (uint32_t)(now_ms - g_last_ms) >= LED_REFRESH_MS)) {
        return;
    }
    if (!g_init) {
        led_hw_init();
    }
    g_dirty = 0;
    g_last_ms = now_ms;
    led_send();
}

void g7_led_power(int pwr)
{
    g_pwr = (u8)pwr;
}

void g7_led_off_now(void)
{
    g_pwr = G7_LED_PWR_DARK;
    if (g_dead) {
        return;
    }
    for (int i = 0; i < G7_LED_MAX; i++) {
        g_frame[i][0] = g_frame[i][1] = g_frame[i][2] = 0;
    }
    if (!g_init) {
        led_hw_init();
    }
    led_send();
}

void g7_led_set(int i, uint8_t r, uint8_t g, uint8_t b)
{
    if (i < 0 || i >= G7_LED_MAX) {
        return;
    }
    g_frame[i][0] = r;
    g_frame[i][1] = g;
    g_frame[i][2] = b;
    g_dirty = 1;
}

void g7_led_fill(uint8_t r, uint8_t g, uint8_t b)
{
    for (int i = 0; i < G7_LED_MAX; i++) {
        g7_led_set(i, r, g, b);
    }
}

static int starts(const char *a, const char *w)
{
    while (*w) {
        if (*a++ != *w++) {
            return 0;
        }
    }
    return *a == '\0' || *a == ' ';
}

static const char *skip(const char *p, int n)
{
    p += n;
    while (*p == ' ') {
        p++;
    }
    return p;
}

static int parse_dec(const char **pp, u32 *v)
{
    const char *p = *pp;
    int any = 0;
    *v = 0;
    while (*p == ' ') p++;
    while (*p >= '0' && *p <= '9') {
        *v = *v * 10u + (u32)(*p++ - '0');
        any = 1;
    }
    *pp = p;
    return any;
}

void __attribute__((noinline)) g7_led_console(const char *a)
{
    u8 c[3];
    u32 i;
    while (*a == ' ') a++;
    if (*a == '\0') {
        g7_log("led: dead=%u auto=%u bright=%u init=%u n=%u stock=%u sent=%u hangs=%u con=%x",
               (unsigned)g_dead, (unsigned)g_auto, (unsigned)(g_st_init ? g_st.bright : G7_LED_BRIGHT),
               (unsigned)g_init, (unsigned)g_n, (unsigned)g_stock,
               (unsigned)g_sent, (unsigned)g_hangs, g_init ? (unsigned)SPI1_CON : 0u);
        for (int k = 0; k < G7_LED_MAX; k++) {
            g7_log("led %d: %02x%02x%02x", k, g_frame[k][0], g_frame[k][1], g_frame[k][2]);
        }
        return;
    }
    g_dead = 0;                                  /* any command re-arms */
    g_hangs = 0;
    if (starts(a, "auto")) {
        g_auto = 1;
        g7_log("led: auto status on");
        return;
    }
    if (starts(a, "bright")) {
        const char *p = skip(a, 6);
        if (!parse_dec(&p, &i) || i < 1u || i > 255u) goto usage;
        if (!g_st_init) {
            g7_led_state_init(&g_st);
            g_st_init = 1;
        }
        g_st.bright = (uint8_t)i;
        g7_log("led: bright %u", (unsigned)i);
        return;
    }
    g_auto = 0;                                  /* manual frame from here on */
    if (starts(a, "off")) {
        g7_led_fill(0, 0, 0);
    } else if (starts(a, "all")) {
        if (!g7_led_parse_rgb(skip(a, 3), c)) goto usage;
        g7_led_fill(c[0], c[1], c[2]);
    } else if (starts(a, "set") || starts(a, "only")) {
        int only = (a[0] == 'o');
        const char *p = skip(a, only ? 4 : 3);
        if (!parse_dec(&p, &i) || i >= G7_LED_MAX || !g7_led_parse_rgb(p, c)) goto usage;
        if (only) g7_led_fill(0, 0, 0);
        g7_led_set((int)i, c[0], c[1], c[2]);
    } else if (starts(a, "groups")) {
        /* 0-2 red, 3-5 green, 6-8 blue: one look maps the chain coarsely. */
        for (int k = 0; k < G7_LED_MAX; k++) {
            g7_led_set(k, k < 3 ? 0x30 : 0, (k >= 3 && k < 6) ? 0x30 : 0, k >= 6 ? 0x30 : 0);
        }
    } else if (starts(a, "n")) {
        const char *p = skip(a, 1);
        if (!parse_dec(&p, &i) || i < 1u || i > G7_LED_MAX) goto usage;
        g_n = (u8)i;
        g_dirty = 1;
    } else if (starts(a, "stock")) {
        g_stock ^= 1u;
        g_dirty = 1;
        g7_log("led: stock timing %s", g_stock ? "on (0xFC/0xC0 @ 6.7 MHz)" : "off (SDK 0x7C/0x60 @ 8 MHz)");
        return;
    } else {
        goto usage;
    }
    g7_log("led: ok, manual (sent next tick; `led auto` for status)");
    return;
usage:
    g7_log("led: usage: led [auto|bright <1-255>|off|all rrggbb|set <i> rrggbb|only <i> rrggbb|groups|n <1-9>|stock]  (ring: rr=amber gg=white)");
}
