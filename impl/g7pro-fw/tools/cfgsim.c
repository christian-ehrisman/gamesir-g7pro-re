/* cfgsim: host harness for the config tool (tools/g7-config, the g7-config
 * skill).  It runs the firmware's own blob checks (g7_cfg_validate,
 * g7_cfg_compile) and remap engine (g7_remap_tick) on a config blob, so the
 * tool can show what the controller will do before anything is sent.
 * Build: make -C impl/g7pro-fw cfgsim  ->  build/cfgsim
 *
 * stdin, one command per line:
 *   blob <hex>         load a blob; prints "valid <rc>" (rc = profile count,
 *                      < 0 = the firmware's g7_cfg_validate error)
 *   dump               compiled view of every profile:
 *                        P <p> shift <k> <trigger> <mode>
 *                        P <p> cell <layer> <input> <set> <flags> <kind> <code> x4
 *                        P <p> gyro <mode> <act> <btn> <space> <p1..p4> <flags> <p5> <p6>
 *                        M <m> <mode> <steps> <cycle ms>        (v3 macros, m 0-based)
 *                        S <m> <k> <kind> <code> <start> <dur>
 *                        end
 *   profile <n>        compile profile n (0-based) and the macros into a fresh engine
 *   press <i>          input i (G7_BTN_*) down from now on
 *   release <i>        input i up from now on
 *   run <ms>           advance the clock in 10 ms ticks (the firmware's app
 *                      tick, notes/19), collecting the output
 *   trace <ms>         like run, and print each tick whose output differs from
 *                      the one before, or that moves the mouse or wheel:
 *                        t <ms since profile> <tokens>|-   (mx:<n> my:<n> wheel:<n>
 *                        are that tick's exact amounts), then "end"
 *   report             "out <tokens>" seen since the last profile/report:
 *                        pad:<i> modbit:<b> key:<usage> mbtn:<n> wheel:up|down
 *                        mx:+|- my:+|- media:<usage> lx|ly|rx|ry:+|- lt rt
 *                        layer:<n> event:<bit> greq:<bit> unsup
 * Errors print "err <text>".  Times start at 1000 ms. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "g7_remap.h"

#define TICK_MS 10u

static uint8_t g_blob[4096];
static unsigned g_len;
static int g_valid = -1;
static g7_remap_t g_r;
static g7_input_t g_in;
static uint32_t g_now = 1000u;

/* collected output */
static uint32_t c_pad;
static uint8_t c_mods, c_mbtn, c_layers, c_events, c_greq;
static uint8_t c_keys[256];
static uint16_t c_media[16];
static unsigned c_media_n;
static int c_wheel_up, c_wheel_dn, c_unsup;
static int c_dir[8];          /* mx- mx+ my- my+ ... see report */
static int c_lx[2], c_ly[2], c_rx[2], c_ry[2], c_lt, c_rt;

static void clear_collect(void)
{
    c_pad = 0; c_mods = c_mbtn = c_layers = c_events = c_greq = 0;
    memset(c_keys, 0, sizeof c_keys);
    c_media_n = 0; c_wheel_up = c_wheel_dn = 0;
    memset(c_dir, 0, sizeof c_dir);
    memset(c_lx, 0, sizeof c_lx); memset(c_ly, 0, sizeof c_ly);
    memset(c_rx, 0, sizeof c_rx); memset(c_ry, 0, sizeof c_ry);
    c_lt = c_rt = 0;
    c_unsup = (int)g_r.unsupported;
}

static int hexv(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void sign(int v, int pair[2])
{
    if (v < 0) pair[0] = 1;
    if (v > 0) pair[1] = 1;
}

static char g_prev[1024];

/* One tick's output as trace tokens. */
static void tick_tokens(const g7_output_t *o, int unsup, char *b, size_t n)
{
    size_t k = 0;
    b[0] = '\0';
#define ADD(...) do { if (k < n) k += (size_t)snprintf(b + k, n - k, __VA_ARGS__); } while (0)
    for (unsigned i = 0; i < 32u; i++) if (o->gamepad_buttons & (1u << i)) ADD(" pad:%u", i);
    for (unsigned j = 0; j < 8u; j++) if (o->kbd_modifiers & (1u << j)) ADD(" modbit:%u", j);
    for (unsigned j = 0; j < o->kbd_key_count && j < sizeof o->kbd_keys; j++) ADD(" key:%u", o->kbd_keys[j]);
    for (unsigned j = 0; j < 8u; j++) if (o->mouse_buttons & (1u << j)) ADD(" mbtn:%u", j + 1u);
    for (unsigned j = 0; j < o->consumer_count && j < 2u; j++) ADD(" media:%u", o->consumer[j]);
    if (o->lx) ADD(" lx:%c", o->lx < 0 ? '-' : '+');
    if (o->ly) ADD(" ly:%c", o->ly < 0 ? '-' : '+');
    if (o->rx) ADD(" rx:%c", o->rx < 0 ? '-' : '+');
    if (o->ry) ADD(" ry:%c", o->ry < 0 ? '-' : '+');
    if (o->lt) ADD(" lt");
    if (o->rt) ADD(" rt");
    if (g_r.layer) ADD(" layer:%u", g_r.layer);
    for (unsigned j = 0; j < 8u; j++) if (g_r.greq & (1u << j)) ADD(" greq:%u", 1u << j);
    if (unsup) ADD(" unsup");
#undef ADD
}

static void tick(int trace)
{
    g7_output_t o;
    memset(&o, 0, sizeof o);
    uint32_t unsup0 = g_r.unsupported;
    g7_remap_tick(&g_r, g_now, &g_in, &o);
    char cur[1024];
    tick_tokens(&o, g_r.unsupported > unsup0, cur, sizeof cur);
    if (trace) {
        if (strcmp(cur, g_prev) || o.mouse_dx || o.mouse_dy || o.wheel) {
            printf("t %u%s", (unsigned)(g_now - 1000u), cur[0] ? cur : " -");
            if (o.mouse_dx) printf(" mx:%d", o.mouse_dx);
            if (o.mouse_dy) printf(" my:%d", o.mouse_dy);
            if (o.wheel) printf(" wheel:%d", o.wheel);
            printf("\n");
        }
    }
    strcpy(g_prev, cur);
    c_pad |= o.gamepad_buttons;
    c_mods |= o.kbd_modifiers;
    for (unsigned j = 0; j < o.kbd_key_count && j < sizeof o.kbd_keys; j++) c_keys[o.kbd_keys[j]] = 1;
    c_mbtn |= o.mouse_buttons;
    if (o.wheel > 0) c_wheel_up = 1;
    if (o.wheel < 0) c_wheel_dn = 1;
    if (o.mouse_dx < 0) c_dir[0] = 1;
    if (o.mouse_dx > 0) c_dir[1] = 1;
    if (o.mouse_dy < 0) c_dir[2] = 1;
    if (o.mouse_dy > 0) c_dir[3] = 1;
    for (unsigned j = 0; j < o.consumer_count && j < 2u; j++) {
        unsigned k;
        for (k = 0; k < c_media_n && c_media[k] != o.consumer[j]; k++) {}
        if (k == c_media_n && c_media_n < 16u) c_media[c_media_n++] = o.consumer[j];
    }
    sign(o.lx, c_lx); sign(o.ly, c_ly); sign(o.rx, c_rx); sign(o.ry, c_ry);
    if (o.lt) c_lt = 1;
    if (o.rt) c_rt = 1;
    if (g_r.layer) c_layers |= (uint8_t)(1u << g_r.layer);
    c_events |= g_r.events;
    c_greq |= g_r.greq;
    g_now += TICK_MS;
}

static void report(void)
{
    printf("out");
    for (unsigned i = 0; i < 32u; i++) if (c_pad & (1u << i)) printf(" pad:%u", i);
    for (unsigned b = 0; b < 8u; b++) if (c_mods & (1u << b)) printf(" modbit:%u", b);
    for (unsigned u = 1; u < 256u; u++) if (c_keys[u]) printf(" key:%u", u);
    for (unsigned b = 0; b < 8u; b++) if (c_mbtn & (1u << b)) printf(" mbtn:%u", b + 1u);
    if (c_wheel_up) printf(" wheel:up");
    if (c_wheel_dn) printf(" wheel:down");
    if (c_dir[0]) printf(" mx:-");
    if (c_dir[1]) printf(" mx:+");
    if (c_dir[2]) printf(" my:-");
    if (c_dir[3]) printf(" my:+");
    for (unsigned k = 0; k < c_media_n; k++) printf(" media:%u", c_media[k]);
    if (c_lx[0]) printf(" lx:-");
    if (c_lx[1]) printf(" lx:+");
    if (c_ly[0]) printf(" ly:-");
    if (c_ly[1]) printf(" ly:+");
    if (c_rx[0]) printf(" rx:-");
    if (c_rx[1]) printf(" rx:+");
    if (c_ry[0]) printf(" ry:-");
    if (c_ry[1]) printf(" ry:+");
    if (c_lt) printf(" lt");
    if (c_rt) printf(" rt");
    for (unsigned l = 1; l < 5u; l++) if (c_layers & (1u << l)) printf(" layer:%u", l);
    for (unsigned b = 0; b < 8u; b++) if (c_events & (1u << b)) printf(" event:%u", 1u << b);
    for (unsigned b = 0; b < 8u; b++) if (c_greq & (1u << b)) printf(" greq:%u", 1u << b);
    if ((int)g_r.unsupported > c_unsup) printf(" unsup");
    printf("\n");
    clear_collect();
}

static void dump(void)
{
    static g7_rprofile_t p;
    for (int pi = 0; pi < g_valid; pi++) {
        int rc = g7_cfg_compile(g_blob, g_len, (unsigned)pi, &p);
        if (rc != 0) {
            printf("err compile %d rc=%d\n", pi, rc);
            continue;
        }
        for (unsigned k = 0; k < 4u; k++) {
            printf("P %d shift %u %u %u\n", pi, k, p.shift_trig[k], p.shift_mode[k]);
        }
        for (unsigned l = 0; l < G7_REMAP_LAYERS; l++) {
            for (unsigned i = 0; i < G7_BTN_COUNT; i++) {
                const g7_rcell_t *c = &p.cell[l][i];
                if (!c->set) continue;
                printf("P %d cell %u %u %u %u", pi, l, i, c->set, c->flags);
                for (unsigned a = 0; a < G7_ACT_COUNT; a++) {
                    printf(" %u %u", c->b[a].kind, c->b[a].code);
                }
                printf("\n");
            }
        }
        printf("P %d gyro %u %u %u %u %u %u %u %u %u %u %u\n", pi, p.gyro.mode, p.gyro.act,
               p.gyro.btn, p.gyro.space, p.gyro.p1, p.gyro.p2, p.gyro.p3, p.gyro.p4,
               p.gyro.flags, p.gyro.p5, p.gyro.p6);
    }
    static g7_rmacro_t mac[G7_MACROS];
    if (g7_cfg_macros(g_blob, g_len, mac) >= 0) {
        for (unsigned m = 0; m < G7_MACROS; m++) {
            if (!mac[m].n) continue;
            printf("M %u %u %u %u\n", m, mac[m].mode, mac[m].n, (unsigned)mac[m].total);
            for (unsigned k = 0; k < mac[m].n; k++) {
                const uint8_t *q = mac[m].step + k * G7_MACRO_STEP;
                printf("S %u %u %u %u %u %u\n", m, k, q[0], q[2] | (q[3] << 8),
                       q[4] | (q[5] << 8), q[6] | (q[7] << 8));
            }
        }
    }
    printf("end\n");
}

int main(void)
{
    static char line[16384];
    while (fgets(line, sizeof line, stdin)) {
        char *s = line;
        size_t n = strlen(s);
        while (n && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' ')) s[--n] = '\0';
        if (!strncmp(s, "blob ", 5)) {
            const char *h = s + 5;
            g_len = 0;
            while (hexv(h[0]) >= 0 && hexv(h[1]) >= 0 && g_len < sizeof g_blob) {
                g_blob[g_len++] = (uint8_t)(hexv(h[0]) * 16 + hexv(h[1]));
                h += 2;
            }
            g_valid = g7_cfg_validate(g_blob, g_len);
            printf("valid %d\n", g_valid);
        } else if (!strcmp(s, "dump")) {
            dump();
        } else if (!strncmp(s, "profile ", 8)) {
            int pi = atoi(s + 8);
            if (g_valid <= 0 || pi < 0 || pi >= g_valid ||
                g7_cfg_macros(g_blob, g_len, g_r.mac) < 0 ||
                g7_cfg_compile(g_blob, g_len, (unsigned)pi, &g_r.prof) != 0) {
                printf("err profile %d\n", pi);
                continue;
            }
            g7_remap_init(&g_r);
            memset(&g_in, 0, sizeof g_in);
            g_now = 1000u;
            g_prev[0] = '\0';
            clear_collect();
            printf("ok\n");
        } else if (!strncmp(s, "press ", 6) || !strncmp(s, "release ", 8)) {
            int down = s[0] == 'p';
            int i = atoi(s + (down ? 6 : 8));
            if (i < 0 || i >= G7_BTN_COUNT) {
                printf("err input %d\n", i);
                continue;
            }
            if (down) g_in.buttons |= G7_BIT(i);
            else g_in.buttons &= ~G7_BIT(i);
            printf("ok\n");
        } else if (!strncmp(s, "run ", 4)) {
            unsigned ms = (unsigned)atoi(s + 4);
            for (unsigned t = 0; t < ms; t += TICK_MS) tick(0);
            printf("ok\n");
        } else if (!strncmp(s, "trace ", 6)) {
            unsigned ms = (unsigned)atoi(s + 6);
            for (unsigned t = 0; t < ms; t += TICK_MS) tick(1);
            printf("end\n");
        } else if (!strcmp(s, "report")) {
            report();
        } else if (n) {
            printf("err unknown %s\n", s);
        }
        fflush(stdout);
    }
    return 0;
}
