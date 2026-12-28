/* hjc723 sticks on the target: UART2 receive-only on PA3.
 *
 * Stock (notes/07 §4.1.1/§4.3): uart_dev_open(tx=-1, rx=IO_PORTA_03,
 * 941176/470588 "baud", frame_length 4, rx_timeout 1) from 0x1e0be38, i.e.
 * UT2 channel 0 (gpio_set_uart2(0)), IRQ20 prio 3.  This is a minimal
 * register-level version of the SDK UT2 driver (cpu/br23/uart_dev.c) with
 * the GameSir C2 fixes (third_party/c2-open-firmware, Apache-2.0):
 *   - the DMA ring index advances by the hardware count HRXCNT, not by
 *     frame_length (the SDK loses bytes when an interrupt runs late);
 *   - interrupt every 128 B into a 2 KiB ring (~40 ms of data);
 *   - baud search starting at 500000 (wire rate measured on the C2);
 *   - the divisor is recomputed whenever clk_get("uart") changes.
 *
 * The chip is powered from PA6 (stock "open pedestal power" 0x1e0827c,
 * active high; measured: PA3 idle without it).  Opened from the app_core
 * loop on its first tick (HYPOTHESES #27 proved 2026-12-21: 533k frames,
 * 0 CRC errors, 0 DMA slips at 500000); frames are parsed in the IRQ
 * handler and the axes processed per tick (src/core/g7_stick.c). */
#include <stdint.h>
#include "g7_stick.h"
#include "g7_stick_target.h"
#include "g7_log.h"
#include "g7_keys.h"
#include "g7_eeprom.h"
#include "g7_trig_target.h"

typedef uint32_t u32;
typedef uint16_t u16;
typedef uint8_t u8;

extern int clk_get(const char *name);
extern u32 gpio_set_uart2(u32 ch);
extern void request_irq(u8 index, u8 priority, void (*handler)(void), u8 cpu_id);
extern void local_irq_disable(void);
extern void local_irq_enable(void);

/* JL_UART2 @ ls_base + 0x2200.  Every register sits on a 32-bit slot
 * (stock 0x1e0727a/0x1e07670/ISR 0x1e1f9ba: BAUD +8, OTCNT +0x10, RXSADR
 * +0x1C, RXEADR +0x20, RXCNT +0x24, HRXCNT +0x28), not the packed u16
 * layout br23.h's JL_UART_TypeDef suggests (measured: writes at the packed
 * offsets read back 0 and the receiver never ran). */
#define UT2_BASE    0x001E2200u
#define UT2_REG(o)  (*(volatile u32 *)(UT2_BASE + (o)))
#define UT2_CON0    UT2_REG(0x00u)
#define UT2_BAUD    UT2_REG(0x08u)
#define UT2_OTCNT   UT2_REG(0x10u)
#define UT2_RXSADR  UT2_REG(0x1Cu)
#define UT2_RXEADR  UT2_REG(0x20u)
#define UT2_RXCNT   UT2_REG(0x24u)
#define UT2_HRXCNT  UT2_REG(0x28u)

#define CON_EN       (1u << 0)
#define CON_RXIE     (1u << 3)    /* RX threshold interrupt enable */
#define CON_OTIE     (1u << 5)    /* idle-timeout interrupt enable */
#define CON_RXDMA    (1u << 6)
#define CON_RDC      (1u << 7)    /* flush DMA count (SDK: "DMA mode") */
#define CON_CLR_OT   (1u << 10)
#define CON_CLR_RX   (1u << 12)
#define CON_CLR_TX   (1u << 13)
#define CON_OT_PND   (1u << 11)
#define CON_RX_PND   (1u << 14)

#define G7_IRQ_UART2 20u
#define RING_SIZE    2048u
#define RX_STEP      128u

static u8 g_ring[RING_SIZE] __attribute__((aligned(4)));
static u32 g_rd;
static g7_hjc_t g_hjc;
static volatile u32 g_irqs, g_slips, g_bogus, g_isr_in;

static const u32 g_bauds[] = { 500000, 470588, 941176, 1000000, 921600,
                               960000, 1500000, 2000000, 460800, 230400 };
static u8 g_baud_idx;
static volatile u8 g_relearn;
/* `stick trace`: raw per-tick means of all 4 axes into a 1024-tick ring
 * (10 s), borrowing the 8 KiB `eeprom` dump buffer (diagnostic only; an
 * `eeprom` command afterwards refills it). */
#define TRACE_N 1024u
static volatile u8 g_trace_on;
static u32 g_trace_n;
static u8 g_open, g_req = 1;   /* open on the first tick */
static u32 g_clk;
static u16 g_val[G7_HJC_AXES];
static u8 g_have;                 /* bit i: g_val[i] valid */
static g7_stick_axis_t g_axis[G7_HJC_AXES];

/* Stored calibration (EEPROM 0x1FA0) and the capture done during the
 * M+View+Menu calibration (g7_trig_target.c drives the stages).  All work
 * happens in app_core (g7_stick_tick); other tasks only post requests. */
static g7_stkrec_t g_rec;
static int g_rec_rc = -9;
enum { SCAL_NONE, SCAL_BEGIN, SCAL_REST, SCAL_SAVE, SCAL_ABORT, SCAL_CLEAR };
static volatile u8 g_scal_req;
static u8 g_scal_stage;            /* 0 idle, 1 averaging rest, 2 sweep */
static u32 g_scal_sum[G7_HJC_AXES], g_scal_n;
static int32_t g_scal_c[G7_HJC_AXES];
static u16 g_scal_min[G7_HJC_AXES], g_scal_max[G7_HJC_AXES];
static int32_t g_lin[G7_HJC_AXES];  /* per axis, HID direction, pre dead zone */
static int16_t g_out[G7_HJC_AXES];  /* lx, ly (up +), rx, ry (up +) */
static g7_stick_snap_t g_snap[2];
static u32 g_snap_ms = G7_STICK_SNAP_MS;

static void ut2_drain(u32 n)
{
    for (u32 i = 0; i < n; i++) {
        g7_hjc_byte(&g_hjc, g_ring[g_rd]);
        g_rd = (g_rd + 1u) & (RING_SIZE - 1u);
    }
}

__attribute__((interrupt("")))
static void g7_ut2_isr(void)
{
    u32 con = UT2_CON0;
    g_isr_in++;
    int rx = (con & CON_RXIE) && (con & CON_RX_PND);
    int ot = (con & CON_OTIE) && (con & CON_OT_PND);
    if (!rx && !ot) {
        return;
    }
    UT2_CON0 |= CON_RDC;
    UT2_CON0 |= CON_CLR_OT;
    UT2_CON0 |= CON_CLR_RX;        /* order as the SDK: count, then clear */
    u32 n = UT2_HRXCNT;
    g_irqs++;
    if (n >= RING_SIZE) {
        g_bogus++;
        n = rx ? RX_STEP : 0u;
    } else if (rx && n != RX_STEP) {
        g_slips++;
    }
    ut2_drain(n);
}

static u32 g_setbaud_n, g_realign_n, g_stall_n;

/* (Re)start receiver + DMA at the start of the ring, with g_rd = 0 so
 * the parser and the DMA write position agree: the exact register order of
 * the boot open, which is the only one measured to work (a partial
 * restart that only cleared EN/RXDMA stopped all reception, 2026-12-21).
 * Interrupts off or not yet requested. */
static void ut2_hw_start(u32 baud)
{
    u32 clk = (u32)clk_get("uart");
    u32 lsb = (u32)clk_get("lsb");
    UT2_CON0 = CON_CLR_TX | CON_CLR_RX | CON_CLR_OT;     /* all off */
    UT2_RXSADR = (u32)(uintptr_t)g_ring;
    UT2_RXEADR = (u32)(uintptr_t)(g_ring + RING_SIZE);
    UT2_RXCNT = RX_STEP;
    UT2_CON0 |= CON_RXDMA | CON_OTIE | CON_RXIE;
    UT2_CON0 &= ~CON_EN;
    UT2_CON0 |= CON_CLR_TX | CON_CLR_RX | CON_CLR_OT;
    UT2_BAUD = (u32)(((clk + baud / 2u) / baud) / 4u - 1u);
    UT2_OTCNT = lsb / 1000u;       /* rx_timeout 1 ms */
    UT2_CON0 |= CON_CLR_TX | CON_CLR_RX | CON_CLR_OT | CON_EN;
    g_clk = clk;
    g_rd = 0;
    g_hjc.n = 0;                   /* drop a partial frame window */
    g_hjc.synced = 0;
}

static void ut2_restart_dma(void)
{
    ut2_hw_start(g_bauds[g_baud_idx]);
    g_realign_n++;
}

static void ut2_set_baud(u32 baud)
{
    g_setbaud_n++;
    ut2_hw_start(baud);
}

static void ut2_open(void)
{
    g7_hjc_init(&g_hjc);
    for (int i = 0; i < G7_HJC_AXES; i++) {
        g7_stick_axis_init(&g_axis[i]);
    }
    if (g_rec_rc == 1 && (g_rec.flags & G7_STKREC_F_CAL)) {
        for (int i = 0; i < G7_HJC_AXES; i++) {
            (void)g7_stick_axis_set_cal(&g_axis[i], g_rec.centre[i],
                                        g_rec.span_neg[i], g_rec.span_pos[i]);
        }
    }
    g_rd = 0;
    *(volatile u32 *)0x001E5000u |= (1u << 6);   /* PA6: stick chip power */
    gpio_set_uart2(0u);            /* UT2 ch0: RX PA3 (stock) */
    /* gpio_set_uart2(0) also makes PA2 (ch0 TX) an output; stock board
     * init (0x1e0bf7c, after the UART open) puts it back to a pull-down
     * input, and TX is unused. */
    {
        volatile u32 *porta = (volatile u32 *)0x001E5000u;
        porta[4] &= ~(1u << 2);    /* PU */
        porta[5] |= (1u << 2);     /* PD */
        porta[2] |= (1u << 2);     /* DIR = in */
        porta[3] |= (1u << 2);     /* DIE */
    }
    UT2_CON0 = CON_CLR_TX | CON_CLR_RX | CON_CLR_OT;
    request_irq(G7_IRQ_UART2, 3u, g7_ut2_isr, 0u);
    ut2_set_baud(g_bauds[g_baud_idx]);
    g_open = 1;
    g7_log("stick: uart2 open PA3 baud=%u clk=%u", (unsigned)g_bauds[g_baud_idx],
           (unsigned)g_clk);
}

/* C2 hjc_stick_baud_check: only bytes without good frames count against a
 * rate, judged from 1.5 s after the first byte, 0.5 s per rate. */
static void baud_check(u32 now)
{
    static u32 last_frames, last_bytes, first_t0, quiet_t0;
    static u8 first, quiet;
    u32 frames = g_hjc.frames, bytes = g_hjc.bytes;
    if (frames != last_frames) {
        last_frames = frames;
        quiet = 0;
        return;
    }
    if (bytes == last_bytes) {
        return;
    }
    last_bytes = bytes;
    if (!first) {
        first = 1;
        first_t0 = now;
    }
    if (now - first_t0 < 1500u) {
        return;
    }
    if (!quiet) {
        quiet = 1;
        quiet_t0 = now;
    }
    if (now - quiet_t0 < 500u) {
        return;
    }
    quiet = 0;
    g_baud_idx = (u8)((g_baud_idx + 1u) % (sizeof(g_bauds) / sizeof(g_bauds[0])));
    local_irq_disable();
    ut2_set_baud(g_bauds[g_baud_idx]);
    g_hjc.seen = 0;
    local_irq_enable();
    g_have = 0;
    g7_log("stick: no good frame for 0.5 s, baud -> %u", (unsigned)g_bauds[g_baud_idx]);
}

static int scal_write(const g7_stkrec_t *r, int erase)
{
    uint8_t page[G7_STKREC_SIZE];
    if (erase) {
        for (unsigned i = 0; i < G7_STKREC_SIZE; i++) {
            page[i] = 0xFFu;
        }
    } else {
        g7_stkrec_encode(r, page);
    }
    return g7_eeprom_write_page(G7_STKREC_ADDR, page, G7_STKREC_SIZE);
}

__attribute__((noinline))
static void scal_handle(u8 r)
{
    static const char *const nm[G7_HJC_AXES] = { "LX", "LY", "RX", "RY" };
    if (r == SCAL_BEGIN) {
        for (int i = 0; i < G7_HJC_AXES; i++) {
            g_scal_sum[i] = 0;
        }
        g_scal_n = 0;
        g_scal_stage = 1;
    } else if (r == SCAL_REST && g_scal_stage == 1u) {
        for (int i = 0; i < G7_HJC_AXES; i++) {
            g_scal_c[i] = g_scal_n ? (int32_t)(g_scal_sum[i] / g_scal_n) : (int32_t)g_val[i];
            g_scal_min[i] = g_scal_max[i] = (u16)g_scal_c[i];
        }
        g_scal_stage = 2;
        g7_log("stickcal: rest LX %d LY %d RX %d RY %d (%u ticks)", (int)g_scal_c[0],
               (int)g_scal_c[1], (int)g_scal_c[2], (int)g_scal_c[3], (unsigned)g_scal_n);
    } else if (r == SCAL_SAVE && g_scal_stage == 2u) {
        g7_stkrec_t rec;
        int ok = 1;
        g_scal_stage = 0;
        rec.flags = G7_STKREC_F_CAL;
        for (int i = 0; i < G7_HJC_AXES; i++) {
            int32_t n = g_scal_c[i] - g_scal_min[i], p = g_scal_max[i] - g_scal_c[i];
            rec.centre[i] = (uint16_t)g_scal_c[i];
            rec.span_neg[i] = (uint16_t)(n > 0 ? n : 0);
            rec.span_pos[i] = (uint16_t)(p > 0 ? p : 0);
            g7_stick_axis_t t;
            g7_stick_axis_init(&t);
            if (g7_stick_axis_set_cal(&t, g_scal_c[i], n, p) != 0) {
                ok = 0;
                g7_log("stickcal: %s c=%d -%d/+%d out of range (spans %d..%d)", nm[i],
                       (int)g_scal_c[i], (int)n, (int)p, G7_STICK_CAL_MIN, G7_STICK_CAL_MAX);
            }
        }
        if (!ok) {
            g7_log("stickcal: NOT saved (rotate both sticks fully around the edge)");
            return;
        }
        int rc = scal_write(&rec, 0);
        if (rc == 0) {
            g_rec = rec;
            g_rec_rc = 1;
            for (int i = 0; i < G7_HJC_AXES; i++) {
                (void)g7_stick_axis_set_cal(&g_axis[i], rec.centre[i], rec.span_neg[i],
                                            rec.span_pos[i]);
            }
        }
        for (int i = 0; i < G7_HJC_AXES; i++) {
            g7_log("stickcal: %s c=%u -%u/+%u", nm[i], (unsigned)rec.centre[i],
                   (unsigned)rec.span_neg[i], (unsigned)rec.span_pos[i]);
        }
        g7_log("stickcal: saved rc=%d", rc);
    } else if (r == SCAL_ABORT) {
        if (g_scal_stage) {
            g7_log("stickcal: aborted");
        }
        g_scal_stage = 0;
    } else if (r == SCAL_CLEAR) {
        int rc = scal_write(0, 1);
        g_rec_rc = 0;
        for (int i = 0; i < G7_HJC_AXES; i++) {
            g7_stick_axis_init(&g_axis[i]);   /* learn again from scratch */
        }
        g7_log("stickcal: record cleared rc=%d, centres relearn (sticks still 2 s)", rc);
    }
}

void g7_stick_cal_begin(void) { g_scal_req = SCAL_BEGIN; }
void g7_stick_cal_rest(void)  { g_scal_req = SCAL_REST; }
void g7_stick_cal_end(int save) { g_scal_req = save ? SCAL_SAVE : SCAL_ABORT; }

/* noinline: keep app_core's frame small (pi32emu p-code, like g7_trig_init). */
__attribute__((noinline)) void g7_stick_init(void)
{
    uint8_t page[G7_STKREC_SIZE];
    g_rec_rc = -9;
    if (g7_eeprom_read(G7_STKREC_ADDR, page, sizeof(page)) == 0) {
        g_rec_rc = g7_stkrec_decode(page, &g_rec);
    }
    if (g_rec_rc == 1 && (g_rec.flags & G7_STKREC_F_CAL)) {
        g7_log("stick: cal rec LX %u -%u/+%u LY %u -%u/+%u", (unsigned)g_rec.centre[0],
               (unsigned)g_rec.span_neg[0], (unsigned)g_rec.span_pos[0],
               (unsigned)g_rec.centre[1], (unsigned)g_rec.span_neg[1],
               (unsigned)g_rec.span_pos[1]);
        g7_log("stick: cal rec RX %u -%u/+%u RY %u -%u/+%u", (unsigned)g_rec.centre[2],
               (unsigned)g_rec.span_neg[2], (unsigned)g_rec.span_pos[2],
               (unsigned)g_rec.centre[3], (unsigned)g_rec.span_neg[3],
               (unsigned)g_rec.span_pos[3]);
    } else {
        g7_log("stick: no cal record (rc=%d), learning at boot", g_rec_rc);
    }
}

__attribute__((noinline))
void g7_stick_tick(uint32_t key1_raw, uint32_t now_ms)
{
    if (!g_open) {
        if (g_req) {
            g_req = 0;
            ut2_open();
        }
        return;
    }
    /* clk_get() is a name lookup: check the UART clock every ~100 ms. */
    static u32 clk_t;
    if (now_ms - clk_t >= 100u) {
        clk_t = now_ms;
        if ((u32)clk_get("uart") != g_clk) {
            local_irq_disable();
            ut2_set_baud(g_bauds[g_baud_idx]);
            local_irq_enable();
        }
        baud_check(now_ms);
        /* Stall watchdog: no frame for 200 ms (the chip streams ~5000/s)
         * -> sticks to 0 and restart the receiver. */
        static u32 st_frames, st_n, st_logged;
        if (g_hjc.frames != st_frames) {
            st_frames = g_hjc.frames;
            st_n = 0;
        } else if (g_hjc.frames && ++st_n >= 2u) {
            st_n = 0;
            g_have = 0;
            for (int i = 0; i < G7_HJC_AXES; i++) {
                g_lin[i] = 0;
                g_out[i] = 0;
            }
            g_stall_n++;
            local_irq_disable();
            ut2_restart_dma();
            local_irq_enable();
            if (st_logged < 20u) {
                st_logged++;
                g7_log("stick: stream stalled -> outputs 0, receiver restarted (#%u)",
                       (unsigned)g_stall_n);
            }
        }
        /* Self-heal (HYPOTHESES #29/#30): over each ~1 s, more than 1 %
         * bad frames means the parser lost step with the DMA ring. */
        static u32 heal_t, heal_bad, heal_fr, heal_logged;
        if (now_ms - heal_t >= 1000u) {
            u32 db = g_hjc.bad - heal_bad, df = g_hjc.frames - heal_fr;
            heal_t = now_ms;
            if (df > 500u && db * 100u > df) {
                local_irq_disable();
                ut2_restart_dma();
                local_irq_enable();
                if (heal_logged < 20u) {
                    heal_logged++;
                    g7_log("stick: %u bad of %u frames in 1 s -> DMA realigned (#%u)",
                           (unsigned)db, (unsigned)df, (unsigned)g_realign_n);
                }
            }
            heal_bad = g_hjc.bad;
            heal_fr = g_hjc.frames;
        }
    }
    if (!g_hjc.frames) {
        return;                    /* nothing streamed yet */
    }
    if (g_scal_req) {
        u8 r = g_scal_req;
        g_scal_req = SCAL_NONE;
        scal_handle(r);
    }
    if (g_relearn) {
        g_relearn = 0;
        for (int i = 0; i < G7_HJC_AXES; i++) {
            g7_stick_axis_relearn(&g_axis[i]);
        }
    }
    /* A stick click presses the magnet past the travel: no span learning. */
    if (key1_raw & G7_KEY1_L3) {
        g7_stick_axis_hold(&g_axis[G7_HJC_LX], now_ms);
        g7_stick_axis_hold(&g_axis[G7_HJC_LY], now_ms);
    }
    if (key1_raw & G7_KEY1_R3) {
        g7_stick_axis_hold(&g_axis[G7_HJC_RX], now_ms);
        g7_stick_axis_hold(&g_axis[G7_HJC_RY], now_ms);
    }
    uint16_t vals[G7_HJC_AXES];
    int gots[G7_HJC_AXES];
    local_irq_disable();
    for (int i = 0; i < G7_HJC_AXES; i++) {
        gots[i] = g7_hjc_take(&g_hjc, i, &vals[i]);
    }
    local_irq_enable();
    for (int i = 0; i < G7_HJC_AXES; i++) {
        uint16_t v = vals[i];
        if (gots[i]) {
            g_val[i] = v;
            g_have |= (u8)(1u << i);
            if (g_scal_stage == 1u) {
                g_scal_sum[i] += v;
            } else if (g_scal_stage == 2u) {
                /* New extremes by >= 256 count as activity (stage timeout). */
                if (v + 256u <= g_scal_min[i] || v >= g_scal_max[i] + 256u) {
                    g7_trig_cal_touch();
                }
                if (v < g_scal_min[i]) g_scal_min[i] = v;
                if (v > g_scal_max[i]) g_scal_max[i] = v;
            }
            /* Partner axis (LX<->LY, RX<->RY) off centre: the stick is
             * deflected, keep this axis' centre. */
            const g7_stick_axis_t *pa = &g_axis[i ^ 1];
            int32_t pd = (int32_t)g_val[i ^ 1] - pa->centre;
            g_axis[i].hold_centre = (pa->phase == G7_STICK_READY &&
                                     (pd > G7_STICK_RECENTRE || pd < -G7_STICK_RECENTRE));
            int32_t o = g7_stick_axis_read(&g_axis[i], (int32_t)v, now_ms);
            /* Raw LY falls pushing up and raw RX falls pushing right
             * (measured); stock flips exactly these two. */
            g_lin[i] = (i == G7_HJC_LY || i == G7_HJC_RX) ? -o : o;
        }
    }
    if (g_scal_stage == 1u && gots[0]) {
        g_scal_n++;
    }
    if (g_trace_on) {
        u16 *tb = (u16 *)(void *)g7_eeprom_dump_buf;
        u32 k = (g_trace_n % TRACE_N) * 4u;
        for (int i = 0; i < G7_HJC_AXES; i++) {
            tb[k + (u32)i] = g_val[i];
        }
        g_trace_n++;
    }
    for (int s2 = 0; s2 < 2; s2++) {
        int32_t ox, oy;
        g7_stick_radial(g_lin[2 * s2], g_lin[2 * s2 + 1], G7_STICK_INNER, &ox, &oy);
        g7_stick_snap(&g_snap[s2], &ox, &oy, now_ms, g_snap_ms);
        g_out[2 * s2] = (int16_t)ox;
        g_out[2 * s2 + 1] = (int16_t)oy;
    }
}

/* Power-off: UART2 off and the stick chip unpowered (PA6 low, notes/16:
 * "sleep/power-off must drop it"). */
void g7_stick_power_off(void)
{
    UT2_CON0 = 0;
    *(volatile u32 *)0x001E5000u &= ~(1u << 6);  /* PA6 OUT = 0 */
}

int16_t g7_stick_out(int axis)
{
    return (axis >= 0 && axis < G7_HJC_AXES) ? g_out[axis] : 0;
}

uint16_t g7_stick_raw(int axis)
{
    return (axis >= 0 && axis < G7_HJC_AXES && (g_have & (1u << axis))) ? g_val[axis] : 0u;
}

int g7_stick_ok(void)
{
    return g_open && g_have == 0x0Fu;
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

void g7_stick_console(const char *a)
{
    if (starts(a, "on")) {
        if (g_open) {
            g7_log("stick: already open");
        } else {
            g_req = 1;             /* opened by app_core on its next tick */
            g7_log("stick: open requested");
        }
        return;
    }
    if (starts(a, "cal")) {
        const char *p = a + 3;
        while (*p == ' ') p++;
        if (starts(p, "clear")) {
            g_scal_req = SCAL_CLEAR;
        } else {
            g7_log("stick: cal rec=%d stage=%u (calibrate with M+View+Menu 2 s or "
                   "`trig cal`; `stick cal clear`)", g_rec_rc, (unsigned)g_scal_stage);
        }
        return;
    }
    if (starts(a, "snap")) {
        const char *p = a + 4;
        u32 v = 0;
        int any = 0;
        while (*p == ' ') p++;
        while (*p >= '0' && *p <= '9') { v = v * 10u + (u32)(*p++ - '0'); any = 1; }
        if (any && v <= 500u) {
            g_snap_ms = v;
        }
        g7_log("stick: anti-snapback window %u ms (0 = off, max 500)", (unsigned)g_snap_ms);
        return;
    }
    if (starts(a, "reopen")) {
        local_irq_disable();
        ut2_restart_dma();
        local_irq_enable();
        g7_log("stick: DMA restarted (#%u)", (unsigned)g_realign_n);
        return;
    }
    if (starts(a, "baud")) {
        /* baud <div>: raw BAUD divisor (wire = uart clk / 4 / (div + 1)),
         * HYPOTHESES #29; bad/frames counters reset. */
        const char *p = a + 4;
        u32 dv = 0;
        while (*p == ' ') p++;
        while (*p >= '0' && *p <= '9') dv = dv * 10u + (u32)(*p++ - '0');
        if (dv < 8u || dv > 200u) {
            g7_log("stick: usage: stick baud <div 8..200> (now %u)", (unsigned)UT2_BAUD);
            return;
        }
        local_irq_disable();
        ut2_restart_dma();
        UT2_CON0 &= ~CON_EN;
        UT2_BAUD = dv;
        UT2_CON0 |= CON_CLR_TX | CON_CLR_RX | CON_CLR_OT | CON_EN;
        g_hjc.bad = 0;
        g_hjc.frames = 1;          /* keep the tick's "streaming" test true */
        g_hjc.bytes = 0;
        g_hjc.glitches = 0;
        local_irq_enable();
        g7_log("stick: BAUD=%u (%u baud) counters reset", (unsigned)dv,
               (unsigned)(g_clk / 4u / (dv + 1u)));
        return;
    }
    if (starts(a, "trace")) {
        g_trace_on = 0;
        g_trace_n = 0;
        g_trace_on = 1;
        g7_log("stick: trace on (10 s ring); `stick dump <axis 0-3> [from]`");
        return;
    }
    if (starts(a, "dump")) {
        /* dump <axis> [from]: 132 ticks of one axis from tick `from` of the
         * frozen ring (oldest = 0), decimal. */
        const char *p = a + 4;
        u32 ax = 0, from = 0;
        g_trace_on = 0;
        while (*p == ' ') p++;
        while (*p >= '0' && *p <= '9') ax = ax * 10u + (u32)(*p++ - '0');
        while (*p == ' ') p++;
        while (*p >= '0' && *p <= '9') from = from * 10u + (u32)(*p++ - '0');
        u32 n = g_trace_n < TRACE_N ? g_trace_n : TRACE_N;
        u32 oldest = g_trace_n - n;
        const u16 *tb = (const u16 *)(const void *)g7_eeprom_dump_buf;
        g7_log("stick dump: axis=%u n=%u from=%u", (unsigned)ax, (unsigned)n, (unsigned)from);
        /* 12 per line: a log line holds ~100 characters. */
        for (u32 l = 0; l < 11u && from + l * 12u < n && ax < 4u; l++) {
            u32 v[12];
            for (u32 j = 0; j < 12u; j++) {
                u32 t = from + l * 12u + j;
                v[j] = t < n ? tb[((oldest + t) % TRACE_N) * 4u + ax] : 0u;
            }
            g7_log("sd %u: %u %u %u %u %u %u %u %u %u %u %u %u",
                   (unsigned)(from + l * 12u), (unsigned)v[0], (unsigned)v[1],
                   (unsigned)v[2], (unsigned)v[3], (unsigned)v[4], (unsigned)v[5],
                   (unsigned)v[6], (unsigned)v[7], (unsigned)v[8], (unsigned)v[9],
                   (unsigned)v[10], (unsigned)v[11]);
        }
        return;
    }
    if (starts(a, "relearn")) {
        g_relearn = 1;             /* done by app_core on its next tick */
        g7_log("stick: centres relearn (keep the sticks still for 2 s)");
        return;
    }
    if (starts(a, "reset")) {
        local_irq_disable();
        g7_hjc_reset_minmax(&g_hjc);
        local_irq_enable();
        g7_log("stick: min/max reset");
        return;
    }
    if (starts(a, "diag")) {
        volatile u32 *porta = (volatile u32 *)0x001E5000u;
        volatile u32 *iomap = (volatile u32 *)0x001E5118u;   /* JL_IOMAP CON0..3 */
        u32 edges = 0, ones = 0, last = (porta[1] >> 3) & 1u;
        for (u32 i = 0; i < 200000u; i++) {
            u32 b = (porta[1] >> 3) & 1u;
            ones += b;
            edges += b ^ last;
            last = b;
        }
        g7_log("stick diag: con0=%x baud=%x hrx=%x rxcnt=%x sadr=%x isr_in=%u",
               (unsigned)UT2_CON0, (unsigned)UT2_BAUD, (unsigned)UT2_HRXCNT,
               (unsigned)UT2_RXCNT, (unsigned)UT2_RXSADR, (unsigned)g_isr_in);
        g7_log("stick diag: PA3 edges=%u ones=%u/200000 porta out=%x dir=%x die=%x pu=%x pd=%x",
               (unsigned)edges, (unsigned)ones, (unsigned)porta[0], (unsigned)porta[2],
               (unsigned)porta[3], (unsigned)porta[4], (unsigned)porta[5]);
        g7_log("stick diag: iomap con0=%x con1=%x con2=%x con3=%x",
               (unsigned)iomap[0], (unsigned)iomap[1], (unsigned)iomap[2], (unsigned)iomap[3]);
        return;
    }
    if (*a) {
        g7_log("stick: usage: stick [reset|relearn|diag|trace|dump <axis> [from]|baud <div>|reopen|snap [ms]|cal [clear]]");
        return;
    }
    g7_hjc_t s;
    local_irq_disable();
    s = g_hjc;
    local_irq_enable();
    g7_log("stick: open=%u baud=%u irq=%u slip=%u bogus=%u setb=%u realign=%u stall=%u",
           (unsigned)g_open, (unsigned)g_bauds[g_baud_idx],
           (unsigned)g_irqs, (unsigned)g_slips, (unsigned)g_bogus,
           (unsigned)g_setbaud_n, (unsigned)g_realign_n, (unsigned)g_stall_n);
    g7_log("stick: bytes=%u frames=%u bad=%u glitch=%u hibit=%u seen=%x snap=%u/%u",
           (unsigned)s.bytes, (unsigned)s.frames, (unsigned)s.bad,
           (unsigned)s.glitches, (unsigned)s.hibit, (unsigned)s.seen,
           (unsigned)g_snap[0].blanked, (unsigned)g_snap[1].blanked);
    static const char *const nm[G7_HJC_AXES] = { "LX", "LY", "RX", "RY" };
    for (int i = 0; i < G7_HJC_AXES; i++) {
        const g7_stick_axis_t *x = &g_axis[i];
        g7_log("stick: %s=%u min=%u max=%u ph=%u c=%d -%d/+%d rs=%u out=%d",
               nm[i], (unsigned)g7_stick_raw(i), (unsigned)s.min[i], (unsigned)s.max[i],
               (unsigned)x->phase, (int)x->centre, (int)x->span_neg, (int)x->span_pos,
               (unsigned)x->restarts, (int)g_out[i]);
    }
}
