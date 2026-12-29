/* Workbench config on the target (notes/18): staging over CDC, RAM preview,
 * guarded EEPROM commit with read-back, boot load, and the remap engine.
 *
 * Contexts: `cfg` console commands run in the g7_log task and only touch the
 * staging buffer; everything that changes the live config or writes the
 * EEPROM is a request handled by app_core (g7_cfg_tick), where EEPROM writes
 * are allowed (one page per tick, so input keeps flowing during a commit).
 * Without a valid stored config the remap engine stays off and app_core keeps
 * the previous engine path: behaviour is unchanged for an unconfigured unit. */
#include <stdint.h>
#include "g7_remap.h"
#include "g7_eemap.h"
#include "g7_eeprom.h"
#include "g7_log.h"
#include "g7_cfg_target.h"
#include "g7_led.h"
#include "g7_led_target.h"
#include "g7_trig_target.h"
#include "g7_imu_target.h"

typedef uint32_t u32;
typedef uint16_t u16;
typedef uint8_t u8;

enum { SRC_NONE = 0, SRC_EEPROM, SRC_RAM };
enum { REQ_NONE = 0, REQ_APPLY, REQ_COMMIT, REQ_REVERT, REQ_CLEAR, REQ_PROFILE };

static u8 g_stage[G7_EE_CFG_SIZE];
static u16 g_stage_len;            /* bytes announced by `cfg begin` */
static u8 g_stage_ok;              /* `cfg end` validated it */
static u8 g_live[G7_EE_CFG_SIZE];
static u16 g_live_len;
static u8 g_src;
static u8 g_nprof, g_prof;
static g7_remap_t g_remap;
static volatile u8 g_req, g_req_arg;
static u8 g_commit_on;
static u16 g_commit_page, g_commit_written;
static u32 g_now;

static const char *src_name(void)
{
    return g_src == SRC_EEPROM ? "eeprom" : g_src == SRC_RAM ? "ram" : "none";
}

int g7_cfg_active(void)
{
    return g_src != SRC_NONE;
}

static int load_live(unsigned prof)
{
    /* Macros point into g_live: rebuild them every time it may have changed
     * (all empty if it is invalid, so nothing plays from stale offsets). */
    int np = g7_cfg_macros(g_live, g_live_len, g_remap.mac);
    if (np >= 0) {
        np = g7_cfg_validate(g_live, g_live_len);
    }
    if (np < 0) {
        return np;
    }
    if (prof >= (unsigned)np) {
        prof = g_live[8];
    }
    int rc = g7_cfg_compile(g_live, g_live_len, prof, &g_remap.prof);
    if (rc == 0) {
        g7_remap_init(&g_remap);
        g_nprof = (u8)np;
        g_prof = (u8)prof;
    }
    return rc;
}

static int ee_read_blob(u8 *dst, u16 *len_out)
{
    u8 hdr[G7_CFG_HDR];
    for (unsigned i = 0; i < G7_CFG_HDR; i++) {
        if (g7_eeprom_read(g7_ee_cfg_addr((u16)i), &hdr[i], 1u) != 0) {
            return -10;
        }
    }
    if (hdr[0] != G7_CFG_MAGIC0 || hdr[1] != G7_CFG_MAGIC1) {
        return 0;                                    /* nothing stored */
    }
    u16 len = (u16)(hdr[4] | (hdr[5] << 8));
    if (len < G7_CFG_HDR || len > G7_EE_CFG_SIZE) {
        return -2;
    }
    for (u16 off = 0; off < len;) {                  /* 32-byte runs never cross A/B */
        u16 n = (u16)(G7_EE_PAGE - (off % G7_EE_PAGE));
        if (n > len - off) n = (u16)(len - off);
        if (g7_eeprom_read(g7_ee_cfg_addr(off), dst + off, n) != 0) {
            return -10;
        }
        off = (u16)(off + n);
    }
    *len_out = len;
    return 1;
}

static void load_from_eeprom(const char *why)
{
    u16 len = 0;
    int rc = ee_read_blob(g_live, &len);
    g_src = SRC_NONE;
    if (rc == 1) {
        g_live_len = len;
        rc = load_live(0xFFu);
        if (rc == 0) {
            g_src = SRC_EEPROM;
        }
    }
    if (g_src == SRC_EEPROM) {
        g7_log("cfg: %s: eeprom len=%u crc=%04x prof=%u/%u", why, (unsigned)g_live_len,
               (unsigned)g7_cfg_crc(g_live, g_live_len), (unsigned)g_prof + 1u,
               (unsigned)g_nprof);
    } else {
        g_live_len = 0;
        g7_log("cfg: %s: no stored config (rc=%d), remap off", why, rc);
    }
}

void __attribute__((noinline)) g7_cfg_init(void)
{
    load_from_eeprom("boot");
}

static void commit_step(void)
{
    /* One page per tick: write only pages that differ (wear), each write is
     * read-back verified by the driver; then verify the whole blob. */
    u16 len = g_stage_len;
    u16 pages = (u16)((len + G7_EE_PAGE - 1u) / G7_EE_PAGE);
    if (g_commit_page < pages) {
        u16 off = (u16)(g_commit_page * G7_EE_PAGE);
        u16 n = (u16)(len - off < G7_EE_PAGE ? len - off : G7_EE_PAGE);
        u16 addr = g7_ee_cfg_addr(off);
        u8 cur[G7_EE_PAGE];
        int rc = g7_eeprom_read(addr, cur, n);
        int same = (rc == 0);
        for (u16 i = 0; same && i < n; i++) {
            same = cur[i] == g_stage[off + i];
        }
        if (!same) {
            rc = g7_eeprom_write_page(addr, g_stage + off, n);
            if (rc != 0) {
                g7_log("cfg: commit FAILED page %u addr %04x rc=%d", (unsigned)g_commit_page,
                       (unsigned)addr, rc);
                g_commit_on = 0;
                load_from_eeprom("after failed commit");
                return;
            }
            g_commit_written++;
        }
        g_commit_page++;
        return;
    }
    g_commit_on = 0;
    u16 rlen = 0;
    int rc = ee_read_blob(g_live, &rlen);
    int match = (rc == 1 && rlen == len);
    for (u16 i = 0; match && i < len; i++) {
        match = g_live[i] == g_stage[i];
    }
    if (!match) {
        g7_log("cfg: commit FAILED read-back (rc=%d len=%u)", rc, (unsigned)rlen);
        load_from_eeprom("after failed commit");
        return;
    }
    g_live_len = len;
    rc = load_live(g_prof);
    g_src = rc == 0 ? SRC_EEPROM : SRC_NONE;
    g7_log("cfg: commit ok len=%u crc=%04x pages=%u written=%u", (unsigned)len,
           (unsigned)g7_cfg_crc(g_live, len), (unsigned)pages, (unsigned)g_commit_written);
    g7_led_event_now(G7_LED_EV_OK, G7_LED_ALL, g_now);
}

static void handle_req(uint32_t now)
{
    u8 req = g_req;
    if (req == REQ_NONE) {
        return;
    }
    g_req = REQ_NONE;
    switch (req) {
    case REQ_APPLY:
        for (u16 i = 0; i < g_stage_len; i++) g_live[i] = g_stage[i];
        g_live_len = g_stage_len;
        if (load_live(g_req_arg) == 0) {
            g_src = SRC_RAM;
            g7_log("cfg: preview len=%u crc=%04x prof=%u/%u (not saved)", (unsigned)g_live_len,
                   (unsigned)g7_cfg_crc(g_live, g_live_len), (unsigned)g_prof + 1u,
                   (unsigned)g_nprof);
        } else {
            g7_log("cfg: preview rejected");
        }
        break;
    case REQ_COMMIT:
        g_commit_on = 1;
        g_commit_page = 0;
        g_commit_written = 0;
        break;
    case REQ_REVERT:
        load_from_eeprom("revert");
        break;
    case REQ_CLEAR: {
        static const u8 blank[G7_CFG_HDR] = {
            0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
        int rc = g7_eeprom_write_page(g7_ee_cfg_addr(0), blank, G7_CFG_HDR);
        g7_log("cfg: clear rc=%d", rc);
        load_from_eeprom("clear");
        break;
    }
    case REQ_PROFILE:
        if (g_src != SRC_NONE && load_live(g_req_arg) == 0) {
            g7_log("cfg: profile %u/%u", (unsigned)g_prof + 1u, (unsigned)g_nprof);
        }
        break;
    default:
        break;
    }
    (void)now;
}

static void profile_cycle(uint32_t now)
{
    unsigned next = (g_prof + 1u) % (g_nprof ? g_nprof : 1u);
    if (load_live(next) == 0) {
        static const u8 masks[4] = {0x01u, 0x03u, 0x0Bu, 0x0Fu};   /* TL, +TR, +BR, all */
        g7_log("cfg: profile %u/%u (button)", (unsigned)g_prof + 1u, (unsigned)g_nprof);
        g7_led_event_now(G7_LED_EV_ON, masks[g_prof & 3u], now);
    }
}

/* ---- live test hooks (notes/18): `cfg press` / `cfg watch` ---------------
 * press: hold input i for ms (ORed into the real buttons) and log the remap
 * engine's output for watch ms; nothing is sent to the host meanwhile, so a
 * test cannot type into whatever is connected.  watch: only log (real
 * presses, sent as usual).  Console context sets the request; app_core runs it. */
static volatile u8 g_t_req, g_t_in;          /* 1 = press, 2 = watch */
static volatile u16 g_t_ms, g_t_watch;
static u32 g_t0, g_inj_end, g_watch_end, g_inj_bit;
static u8 g_watch_on, g_quiet;
static g7_output_t g_last;
static u8 g_last_layer;               /* layer at the last watch_log line */

static void test_start(u32 now)
{
    if (!g_t_req) {
        return;
    }
    if (g_watch_on) {
        g7_log("cfg: t end (replaced)");
    }
    g_t0 = now;
    g_watch_end = now + g_t_watch;
    g_watch_on = 1;
    g_quiet = g_t_req == 1u;
    g_inj_bit = g_t_req == 1u ? G7_BIT(g_t_in) : 0u;
    g_inj_end = now + g_t_ms;
    static const g7_output_t zero;
    g_last = zero;
    g_last_layer = 0;
    g7_log("cfg: t start %s in=%u ms=%u watch=%u prof=%u", g_quiet ? "press" : "watch",
           (unsigned)g_t_in, (unsigned)g_t_ms, (unsigned)g_t_watch, (unsigned)g_prof + 1u);
    g_t_req = 0;
}

static int out_same(const g7_output_t *a, const g7_output_t *b)
{
    if (a->gamepad_buttons != b->gamepad_buttons || a->kbd_modifiers != b->kbd_modifiers ||
        a->kbd_key_count != b->kbd_key_count || a->mouse_buttons != b->mouse_buttons ||
        a->consumer_count != b->consumer_count) {
        return 0;
    }
    for (unsigned j = 0; j < a->kbd_key_count && j < sizeof a->kbd_keys; j++) {
        if (a->kbd_keys[j] != b->kbd_keys[j]) return 0;
    }
    for (unsigned j = 0; j < a->consumer_count && j < 2u; j++) {
        if (a->consumer[j] != b->consumer[j]) return 0;
    }
    return 1;
}

static void watch_log(u32 now, const g7_output_t *o)
{
    /* A shift button changes only the layer, not the output: log that too, or `try` never
     * sees the layer turn on. */
    if (!out_same(o, &g_last) || o->mouse_dx || o->mouse_dy || o->wheel ||
        g_remap.layer != g_last_layer) {
        g7_log("cfg: o %u b=%x m=%x k=%x,%x,%x,%x mb=%x c=%x,%x x=%d y=%d w=%d l=%u",
               (unsigned)(now - g_t0), (unsigned)o->gamepad_buttons, (unsigned)o->kbd_modifiers,
               (unsigned)o->kbd_keys[0], (unsigned)o->kbd_keys[1], (unsigned)o->kbd_keys[2],
               (unsigned)o->kbd_keys[3], (unsigned)o->mouse_buttons,
               o->consumer_count > 0u ? (unsigned)o->consumer[0] : 0u,
               o->consumer_count > 1u ? (unsigned)o->consumer[1] : 0u,
               (int)o->mouse_dx, (int)o->mouse_dy, (int)o->wheel, (unsigned)g_remap.layer);
    }
    g_last = *o;
    g_last_layer = g_remap.layer;
    if ((int32_t)(now - g_watch_end) >= 0) {
        g7_log("cfg: t end %u", (unsigned)(now - g_t0));
        g_watch_on = 0;
        g_quiet = 0;
        g_inj_bit = 0;
    }
}

static void quiet_out(g7_output_t *o)
{
    o->gamepad_buttons = 0;
    o->kbd_modifiers = 0;
    o->kbd_key_count = 0;
    for (unsigned j = 0; j < sizeof o->kbd_keys; j++) o->kbd_keys[j] = 0;
    o->mouse_buttons = 0;
    o->mouse_dx = o->mouse_dy = 0;
    o->wheel = 0;
    o->consumer_count = 0;
    o->consumer[0] = o->consumer[1] = 0;
    o->lt = o->rt = 0;
}

int __attribute__((noinline)) g7_cfg_tick(uint32_t now, const g7_input_t *in, g7_output_t *out)
{
    g_now = now;
    handle_req(now);
    if (g_commit_on) {
        commit_step();
    }
    if (g_src == SRC_NONE) {
        g_t_req = 0;
        g_watch_on = g_quiet = 0;
        g_inj_bit = 0;
        g7_imu_apply(0, in, 0, 0, out);              /* bias tracking only */
        return 0;
    }
    test_start(now);
    g7_input_t tin;
    if (g_inj_bit && (int32_t)(now - g_inj_end) < 0) {
        tin = *in;
        tin.buttons |= g_inj_bit;
        in = &tin;
    }
    g7_remap_tick(&g_remap, now, in, out);
    if (g_watch_on) {
        int q = g_quiet;
        watch_log(now, out);
        if (q) {
            quiet_out(out);
        }
    }
    g7_imu_apply(&g_remap.prof.gyro, in, g_remap.layer, g_remap.greq, out);
    if (g_remap.events & G7_REMAP_EV_PROFILE_CYCLE) {
        profile_cycle(now);
    }
    if (g_remap.events & G7_REMAP_EV_HAIR_TOGGLE) {
        int on = g7_trig_set_hair(0, -1);
        (void)g7_trig_set_hair(1, on);
        g7_led_event_now(on ? G7_LED_EV_ON : G7_LED_EV_OFF, G7_LED_ALL, now);
    }
    return 1;
}

/* ---- console (g7_log task) ---------------------------------------------- */

static int starts(const char *a, const char *w)
{
    while (*w) {
        if (*a++ != *w++) return 0;
    }
    return *a == '\0' || *a == ' ';
}

static const char *skipw(const char *p)
{
    while (*p && *p != ' ') p++;
    while (*p == ' ') p++;
    return p;
}

static int dec(const char **pp, u32 *v)
{
    const char *p = *pp;
    int any = 0;
    *v = 0;
    while (*p >= '0' && *p <= '9') { *v = *v * 10u + (u32)(*p++ - '0'); any = 1; }
    while (*p == ' ') p++;
    *pp = p;
    return any;
}

static int hexv(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int busy(void)
{
    return g_req != REQ_NONE || g_commit_on;
}

void __attribute__((noinline)) g7_cfg_console(const char *a)
{
    u32 v, off;
    while (*a == ' ') a++;
    if (*a == '\0') {
        g7_log("cfg: src=%s len=%u crc=%04x prof=%u/%u layer=%u stage=%u%s busy=%u unsup=%u",
               src_name(), (unsigned)g_live_len,
               g_live_len ? (unsigned)g7_cfg_crc(g_live, g_live_len) : 0u,
               (unsigned)g_prof + 1u, (unsigned)g_nprof, (unsigned)g_remap.layer,
               (unsigned)g_stage_len, g_stage_ok ? "ok" : "", (unsigned)busy(),
               (unsigned)g_remap.unsupported);
        return;
    }
    const char *p = skipw(a);
    if (starts(a, "begin")) {
        if (busy() || !dec(&p, &v) || v < G7_CFG_HDR || v > G7_EE_CFG_SIZE) goto bad;
        g_stage_len = (u16)v;
        g_stage_ok = 0;
        for (u32 i = 0; i < v; i++) g_stage[i] = 0;
        g7_log("cfg: begin %u", (unsigned)v);
    } else if (starts(a, "w")) {
        if (busy() || !dec(&p, &off) || off >= g_stage_len) goto bad;
        u32 n = 0;
        while (hexv(p[0]) >= 0 && hexv(p[1]) >= 0 && off + n < g_stage_len) {
            g_stage[off + n] = (u8)(hexv(p[0]) * 16 + hexv(p[1]));
            p += 2;
            n++;
        }
        if (n == 0u || hexv(p[0]) >= 0) goto bad;
        g_stage_ok = 0;
        g7_log("cfg: ok %u", (unsigned)off);
    } else if (starts(a, "end")) {
        int rc = g7_cfg_validate(g_stage, g_stage_len);
        g_stage_ok = rc > 0;
        g7_log("cfg: staged len=%u crc=%04x rc=%d", (unsigned)g_stage_len,
               (unsigned)g7_cfg_crc(g_stage, g_stage_len), rc);
    } else if (starts(a, "apply") || starts(a, "commit")) {
        int commit = a[0] == 'c';
        if (busy() || !g_stage_ok) goto bad;
        g_req_arg = dec(&p, &v) && v >= 1u && v <= 4u ? (u8)(v - 1u) : 0xFFu;
        g_req = commit ? REQ_COMMIT : REQ_APPLY;
        g7_log("cfg: %s queued", commit ? "commit" : "preview");
    } else if (starts(a, "revert")) {
        if (busy()) goto bad;
        g_req = REQ_REVERT;
    } else if (starts(a, "clear")) {
        if (busy()) goto bad;
        g_req = REQ_CLEAR;
    } else if (starts(a, "profile")) {
        if (busy() || !dec(&p, &v) || v < 1u || v > 4u) goto bad;
        g_req_arg = (u8)(v - 1u);
        g_req = REQ_PROFILE;
    } else if (starts(a, "press") || starts(a, "watch")) {
        /* `cfg press <input 0-22> <ms> [watch ms]` / `cfg watch <ms>` */
        int press = a[0] == 'p';
        u32 in = 0, ms = 0, w;
        if (g_src == SRC_NONE || g_t_req) goto bad;
        if (press) {
            if (!dec(&p, &in) || in >= G7_BTN_COUNT || !dec(&p, &ms) || ms < 10u || ms > 10000u) goto bad;
            w = dec(&p, &w) ? w : ms + 500u;
        } else {
            if (!dec(&p, &w)) goto bad;
        }
        if (w < ms || w > 15000u) goto bad;
        g_t_in = (u8)in;
        g_t_ms = (u16)ms;
        g_t_watch = (u16)w;
        g_t_req = press ? 1u : 2u;
    } else if (starts(a, "read")) {
        /* `cfg read <off>`: 4 lines of 32 bytes of the live blob. */
        if (!dec(&p, &off)) off = 0;
        for (int l = 0; l < 4 && off < g_live_len; l++) {
            char hx[65];
            u32 n = g_live_len - off < 32u ? g_live_len - off : 32u;
            static const char d[] = "0123456789abcdef";
            for (u32 i = 0; i < n; i++) {
                hx[2 * i] = d[g_live[off + i] >> 4];
                hx[2 * i + 1] = d[g_live[off + i] & 15u];
            }
            hx[2 * n] = '\0';
            g7_log("cfg: r %u %s", (unsigned)off, hx);
            off += n;
        }
        if (off >= g_live_len) {
            g7_log("cfg: r end %u", (unsigned)g_live_len);
        }
    } else {
        goto bad;
    }
    return;
bad:
    g7_log("cfg: err busy=%u (begin <n>|w <off> <hex>|end|apply|commit|revert|clear|"
           "profile <p>|read <off>|press <in> <ms> [w]|watch <ms>)", (unsigned)busy());
}
