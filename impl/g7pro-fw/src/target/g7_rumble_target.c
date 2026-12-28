/* Rumble glue: host output report 3 (BT) -> g7_rumble core -> motor slots.
 *
 * The BT stack's output callback (g7_bt_hid_output, BT task) posts the
 * report into a seqlock mailbox; app_core consumes it in g7_rumble_tick().
 * Host rumble stops when the link drops, the power-off sequence starts, or
 * the core's own timing ends it.  CDC `rumble ...` drives single motor slots
 * for identification (capped at 3 s).
 *
 * Logical motor -> slot (g7_motor.h).  Stock pairs ch0/ch2 (100/140 Hz) and
 * ch1/ch4 (18 kHz) in its rumble state machine (0x1e16ebc reads them from
 * adjacent bytes), so the low-frequency pair is taken as the trigger
 * motors and the 18 kHz pair as the grips.  Which side is which is not
 * confirmed: `rumble id` exists to find out (notes/23). */
#include <stddef.h>
#include <stdint.h>

#include "g7_rumble.h"
#include "g7_rumble_target.h"
#include "g7_motor.h"
#include "g7_bt.h"
#include "g7_log.h"
#include "g7_power_target.h"

typedef uint32_t u32;
typedef uint8_t u8;

extern int clk_get(const char *name);

#define MB_MAX        9u
#define TEST_MAX_MS   3000u
#define CLK_CHECK_MS  1000u

/* Logical (G7_RUM_*) -> motor slot.  From the live `rumble id` test
 * (2026-12-25): slot0 = bottom left, slot1 = top right, slot2 = bottom
 * right, slot3 = top left (bottom = grip, top = trigger). */
static u8 g_map[G7_RUM_N] = {
    0u,   /* LEFT  grip    -> slot 0, ch0 PA0 100 Hz */
    2u,   /* RIGHT grip    -> slot 2, ch2 PB7 140 Hz */
    3u,   /* LT    trigger -> slot 3, ch4 PA9 18 kHz */
    1u,   /* RT    trigger -> slot 1, ch1 PB0 18 kHz */
};

static volatile u32 g_mb_seq;
static volatile u8 g_mb[MB_MAX];
static volatile u8 g_mb_n;
volatile u32 g7_rumble_posts;

static u32 g_mb_seen;
static g7_rumble_t g_rum;
static u8 g_ready;
static u8 g_off;
static u8 g_link_was;
static u32 g_clk_t;

/* CDC test: per-slot duty with an end time; `id` sequence. */
static uint16_t g_test_duty[G7_MOTOR_N];
static u32 g_test_end[G7_MOTOR_N];
static u8 g_test_on;
static u8 g_id_step;            /* 0 = no sequence */
static u32 g_id_t;

static volatile u8 g_cmd_off;   /* set by the log task, consumed by app_core */
static volatile u8 g_cmd_id;
static volatile u8 g_cmd_set;
static volatile u8 g_cmd_slot;
static volatile uint16_t g_cmd_duty;
static volatile uint16_t g_cmd_ms;

void g7_rumble_post(const uint8_t *d, unsigned n)
{
    if (n > MB_MAX) {
        n = MB_MAX;
    }
    g_mb_seq++;                 /* odd: writing */
    for (unsigned i = 0; i < n; i++) {
        g_mb[i] = d[i];
    }
    g_mb_n = (u8)n;
    g_mb_seq++;                 /* even: complete */
    g7_rumble_posts++;
}

void g7_rumble_boot(void)
{
    int rc = g7_motor_hw_init();
    g7_rumble_init(&g_rum);
    g_ready = 1;
    g7_log("rumble: motors %s clk=%u pr=%u/%u/%u/%u", rc == 0 ? "ready" : "NO CLOCK",
           (unsigned)g7_motor_hw_clk(), (unsigned)g7_motor_hw_pr(0), (unsigned)g7_motor_hw_pr(1),
           (unsigned)g7_motor_hw_pr(2), (unsigned)g7_motor_hw_pr(3));
}

static void take_mailbox(u32 now)
{
    u32 s = g_mb_seq;
    if (s == g_mb_seen || (s & 1u)) {
        return;
    }
    u8 buf[MB_MAX];
    unsigned n = g_mb_n;
    if (n > MB_MAX) {
        n = MB_MAX;
    }
    for (unsigned i = 0; i < n; i++) {
        buf[i] = g_mb[i];
    }
    if (g_mb_seq != s) {
        return;                 /* overwritten while copying: next tick */
    }
    g_mb_seen = s;
    (void)g7_rumble_parse(&g_rum, buf, n, now);
}

static void test_cmds(u32 now)
{
    if (g_cmd_off) {
        g_cmd_off = 0;
        g_id_step = 0;
        g_test_on = 0;
        for (unsigned i = 0; i < G7_MOTOR_N; i++) {
            g_test_duty[i] = 0;
        }
        g7_rumble_stop(&g_rum);
    }
    if (g_cmd_set) {
        unsigned s = g_cmd_slot;
        g_cmd_set = 0;
        g_id_step = 0;
        if (s < G7_MOTOR_N) {
            g_test_duty[s] = g_cmd_duty;
            g_test_end[s] = now + g_cmd_ms;
            g_test_on = 1;
        }
    }
    if (g_cmd_id) {
        g_cmd_id = 0;
        g_id_step = 1;
        g_id_t = now;
        g_test_on = 1;
    }
}

/* `rumble id`: slot k (0..3) buzzes k+1 times, 400 ms on / 400 ms off,
 * 2 s between slots.  Step counter walks a fixed timeline. */
static void id_sequence(u32 now)
{
    if (!g_id_step) {
        return;
    }
    u32 t = now - g_id_t;
    u32 base = 0;
    for (unsigned s = 0; s < G7_MOTOR_N; s++) {
        u32 len = (s + 1u) * 800u;
        if (t < base + len) {
            u32 in = (t - base) % 800u;
            for (unsigned k = 0; k < G7_MOTOR_N; k++) {
                g_test_duty[k] = 0;
            }
            g_test_duty[s] = in < 400u ? 7000u : 0u;
            for (unsigned k = 0; k < G7_MOTOR_N; k++) {
                g_test_end[k] = now + 50u;
            }
            return;
        }
        base += len + 2000u;
        if (t < base) {
            for (unsigned k = 0; k < G7_MOTOR_N; k++) {
                g_test_duty[k] = 0;
                g_test_end[k] = now + 50u;
            }
            return;
        }
    }
    g_id_step = 0;
    for (unsigned k = 0; k < G7_MOTOR_N; k++) {
        g_test_duty[k] = 0;
    }
    g7_log("rumble: id done (slot0 x1, slot1 x2, slot2 x3, slot3 x4)");
}

void g7_rumble_tick(uint32_t now)
{
    if (!g_ready) {
        return;
    }
    if (g7_power_off_pending()) {
        if (!g_off) {
            g_off = 1;
            g7_rumble_stop(&g_rum);
            g_id_step = 0;
            g_test_on = 0;
            for (unsigned i = 0; i < G7_MOTOR_N; i++) {
                g7_motor_hw_set(i, 0);
            }
        }
        return;
    }
    if (now - g_clk_t >= CLK_CHECK_MS) {
        g_clk_t = now;
        u32 clk = (u32)clk_get("mcpwm");
        if (clk != g7_motor_hw_clk() && !g_rum.active && !g_test_on) {
            (void)g7_motor_hw_init();
            g7_log("rumble: mcpwm clock %u, motors re-initialised", (unsigned)clk);
        }
    }

    take_mailbox(now);
    test_cmds(now);
    {
        /* Link lost: stop host rumble (CDC `rumble host` works unlinked). */
        u8 up = g7_bt_link_up() ? 1u : 0u;
        if (g_link_was && !up) {
            g7_rumble_stop(&g_rum);
        }
        g_link_was = up;
    }

    uint8_t amp[G7_RUM_N];
    (void)g7_rumble_out(&g_rum, now, amp);
    unsigned duty[G7_MOTOR_N] = {0};
    for (unsigned m = 0; m < G7_RUM_N; m++) {
        unsigned s = g_map[m];
        unsigned d = g7_rumble_duty(amp[m]);
        if (s < G7_MOTOR_N && d > duty[s]) {
            duty[s] = d;
        }
    }

    if (g_test_on) {
        id_sequence(now);
        unsigned any = 0;
        for (unsigned s = 0; s < G7_MOTOR_N; s++) {
            if (g_test_duty[s] != 0u && (int32_t)(now - g_test_end[s]) >= 0) {
                g_test_duty[s] = 0;
            }
            if (g_test_duty[s] > duty[s]) {
                duty[s] = g_test_duty[s];
            }
            any |= g_test_duty[s];
        }
        if (!any && !g_id_step) {
            g_test_on = 0;
        }
    }
    for (unsigned s = 0; s < G7_MOTOR_N; s++) {
        g7_motor_hw_set(s, duty[s]);
    }
}

void g7_rumble_power_off(void)
{
    g7_motor_hw_off();
}

/* ---- CDC `rumble ...` (log task) ------------------------------------------ */
static const char *skip_sp(const char *p)
{
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    return p;
}

static int word(const char *a, const char *w)
{
    while (*w) {
        if (*a++ != *w++) {
            return 0;
        }
    }
    return *a == '\0' || *a == ' ' || *a == '\t';
}

static const char *dec(const char *p, u32 *v, int *ok)
{
    *v = 0;
    *ok = 0;
    while (*p >= '0' && *p <= '9') {
        *v = *v * 10u + (u32)(*p++ - '0');
        *ok = 1;
    }
    return p;
}

static const char *const k_mname[G7_RUM_N] = {"left", "right", "LT", "RT"};

__attribute__((noinline)) void g7_rumble_console(const char *a)
{
    a = skip_sp(a);
    if (*a == '\0') {
        g7_log("rumble: posts=%u ok=%u ignored=%u active=%u amp L%u R%u LT%u RT%u",
               (unsigned)g7_rumble_posts, (unsigned)g_rum.accepted, (unsigned)g_rum.ignored,
               (unsigned)g_rum.active, (unsigned)g_rum.amp[G7_RUM_LEFT],
               (unsigned)g_rum.amp[G7_RUM_RIGHT], (unsigned)g_rum.amp[G7_RUM_LT],
               (unsigned)g_rum.amp[G7_RUM_RT]);
        g7_log("rumble: duty s0=%u s1=%u s2=%u s3=%u clk=%u map L%u R%u LT%u RT%u",
               g7_motor_hw_duty(0), g7_motor_hw_duty(1), g7_motor_hw_duty(2),
               g7_motor_hw_duty(3), (unsigned)g7_motor_hw_clk(), (unsigned)g_map[0],
               (unsigned)g_map[1], (unsigned)g_map[2], (unsigned)g_map[3]);
        return;
    }
    if (word(a, "off")) {
        g_cmd_off = 1;
        g7_log("rumble: off");
        return;
    }
    if (word(a, "id")) {
        g_cmd_id = 1;
        g7_log("rumble: id: slot0 buzzes 1x, slot1 2x, slot2 3x, slot3 4x (2 s gaps)");
        return;
    }
    if (word(a, "map")) {
        /* rumble map <left> <right> <LT> <RT>  (slots 0-3, RAM only) */
        u32 v[G7_RUM_N];
        int ok = 0;
        const char *p = skip_sp(a + 3);
        for (unsigned i = 0; i < G7_RUM_N; i++) {
            p = skip_sp(dec(p, &v[i], &ok));
            if (!ok || v[i] >= G7_MOTOR_N) {
                goto usage;
            }
        }
        for (unsigned i = 0; i < G7_RUM_N; i++) {
            g_map[i] = (u8)v[i];
        }
        g7_log("rumble: map %s=%u %s=%u %s=%u %s=%u (RAM only)", k_mname[0], (unsigned)v[0],
               k_mname[1], (unsigned)v[1], k_mname[2], (unsigned)v[2], k_mname[3], (unsigned)v[3]);
        return;
    }
    if (word(a, "host")) {
        /* rumble host <left> <right> <LT> <RT>: as an SDL 5-byte report. */
        u32 v[G7_RUM_N];
        int ok = 0;
        const char *p = skip_sp(a + 4);
        for (unsigned i = 0; i < G7_RUM_N; i++) {
            p = skip_sp(dec(p, &v[i], &ok));
            if (!ok || v[i] > 255u) {
                goto usage;
            }
        }
        uint8_t r[5] = {0x0F, (uint8_t)v[2], (uint8_t)v[3], (uint8_t)v[0], (uint8_t)v[1]};
        g7_rumble_post(r, sizeof(r));
        g7_log("rumble: host L%u R%u LT%u RT%u (stops after %u s or `rumble off`)",
               (unsigned)v[0], (unsigned)v[1], (unsigned)v[2], (unsigned)v[3],
               (unsigned)(G7_RUM_RAW_TIMEOUT_MS / 1000u));
        return;
    }
    {
        /* rumble <slot 0-3> <percent 0-100> [ms <= 3000] */
        u32 s, pc, ms = 1000u;
        int ok;
        const char *p = skip_sp(dec(a, &s, &ok));
        if (!ok || s >= G7_MOTOR_N) {
            goto usage;
        }
        p = skip_sp(dec(p, &pc, &ok));
        if (!ok || pc > 100u) {
            goto usage;
        }
        if (*p) {
            p = skip_sp(dec(p, &ms, &ok));
            if (!ok) {
                goto usage;
            }
        }
        if (ms > TEST_MAX_MS) {
            ms = TEST_MAX_MS;
        }
        g_cmd_slot = (u8)s;
        g_cmd_duty = (uint16_t)(pc * 100u);
        g_cmd_ms = (uint16_t)ms;
        g_cmd_set = 1;
        g7_log("rumble: slot %u at %u%% for %u ms", (unsigned)s, (unsigned)pc, (unsigned)ms);
        return;
    }
usage:
    g7_log("rumble: usage: rumble [off|id|<slot 0-3> <pct> [ms]|host L R LT RT|map L R LT RT]");
}
