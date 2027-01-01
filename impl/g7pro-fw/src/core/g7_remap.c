/* Workbench remap model: blob parsing/compilation and the per-tick engine.
 * See include/g7_remap.h for the format and notes/18 for the behaviour. */
#include "g7_remap.h"
#include "g7_lkrec.h"

enum { PH_IDLE = 0, PH_DECIDE, PH_HELD_TAP, PH_HELD_HOLD, PH_WAIT_DBL, PH_DBL_HELD };

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

uint16_t g7_cfg_crc(const uint8_t *blob, unsigned len)
{
    return len > 8u ? g7_lkrec_crc16(blob + 8, len - 8u) : 0xFFFFu;
}

static int kind_ok(uint8_t kind, uint16_t code)
{
    switch (kind) {
    case G7_RK_NONE:  return 1;
    case G7_RK_PAD:   return code < G7_BTN_COUNT || (code >= G7_PAD_LS_UP && code <= G7_PAD_RS_RIGHT);
    case G7_RK_KBD:   return (code & 0xFFu) <= 0xE7u;    /* high byte: modifier mask */
    case G7_RK_MSE:   return (code >= G7_MSE_LEFT && code <= G7_MSE_FORWARD) ||
                             code == G7_MSE_WHEEL_UP || code == G7_MSE_WHEEL_DOWN ||
                             (code >= G7_MSE_CUR_UP && code <= G7_MSE_CUR_RIGHT) ||
                             (code >= G7_MSE_SNIPER && code <= G7_MSE_GYRO_RECENTER);
    case G7_RK_MEDIA: return code != 0u;
    case G7_RK_SHIFT: return (code & 0xFFu) >= 1u && (code & 0xFFu) <= 4u && (code & ~0x1FFu) == 0u;
    case G7_RK_MACRO: return code < 8u;
    case G7_RK_SYS:   return code == G7_SYS_PROFILE_CYCLE || code == G7_SYS_HAIR_TOGGLE;
    default:          return 0;
    }
}

/* Macro steps: output kinds only (no shift, macro or system actions). */
static int step_ok(uint8_t kind, uint16_t code)
{
    switch (kind) {
    case G7_RK_PAD: case G7_RK_KBD: case G7_RK_MSE: case G7_RK_MEDIA:
        return kind_ok(kind, code);
    case G7_MK_MOVE_X: case G7_MK_MOVE_Y:
        return 1;
    default:
        return 0;
    }
}

/* Walks the v3 macro section at off; returns the offset after it, or -7. */
static int walk_macros(const uint8_t *blob, unsigned len, unsigned off)
{
    if (off + 1u > len) {
        return -7;
    }
    unsigned cnt = blob[off++];
    if (cnt > G7_MACROS) {
        return -7;
    }
    for (unsigned m = 0; m < cnt; m++) {
        if (off + G7_MACRO_HDR > len) {
            return -7;
        }
        unsigned mode = blob[off], n = blob[off + 1u], nl = blob[off + 2u];
        if (mode >= G7_MMODE_COUNT || n > G7_MACRO_STEPS || nl > G7_MACRO_NAME) {
            return -7;
        }
        off += G7_MACRO_HDR + nl;
        if (off + n * G7_MACRO_STEP > len) {
            return -7;
        }
        for (unsigned k = 0; k < n; k++, off += G7_MACRO_STEP) {
            const uint8_t *q = blob + off;
            if (q[1] != 0u || !step_ok(q[0], rd16(q + 2))) {
                return -7;
            }
        }
    }
    return (int)off;
}

/* Walks the profile sections; returns the offset after profile `stop`
 * (or after all), or <0. */
static int gyro_ok(const uint8_t *q)
{
    return q[0] < G7_GYRO_MODES && q[1] < G7_GACT_COUNT &&
           (q[2] == G7_REMAP_NONE_IN || q[2] < G7_BTN_COUNT) && q[3] < G7_GSPACE_COUNT &&
           (q[8] & 0xFCu) == 0u;
}

static int walk(const uint8_t *blob, unsigned len, unsigned nprof)
{
    unsigned off = G7_CFG_HDR;
    unsigned gy = blob[2] >= 2u ? G7_CFG_GYRO : 0u;
    for (unsigned p = 0; p < nprof; p++) {
        if (off + G7_CFG_PROF_HDR > len) {
            return -4;
        }
        for (unsigned k = 0; k < 4u; k++) {
            uint8_t t = blob[off + k];
            if (t != G7_REMAP_NONE_IN && t >= G7_BTN_COUNT) {
                return -4;
            }
            if (blob[off + 4u + k] > 1u) {
                return -4;
            }
        }
        unsigned n = rd16(blob + off + 8u);
        off += G7_CFG_PROF_HDR;
        if (off + n * G7_CFG_ENTRY > len) {
            return -4;
        }
        for (unsigned e = 0; e < n; e++, off += G7_CFG_ENTRY) {
            const uint8_t *q = blob + off;
            if (q[0] >= G7_REMAP_LAYERS || q[1] >= G7_BTN_COUNT || (q[2] & 0xCCu) != 0u ||
                !kind_ok(q[3], rd16(q + 4))) {
                return -5;
            }
        }
        if (gy) {
            if (off + gy > len || !gyro_ok(blob + off)) {
                return -5;
            }
            off += gy;
        }
    }
    return (int)off;
}

int g7_cfg_validate(const uint8_t *blob, unsigned len)
{
    if (!blob || len < G7_CFG_HDR || blob[0] != G7_CFG_MAGIC0 || blob[1] != G7_CFG_MAGIC1 ||
        blob[2] < 1u || blob[2] > G7_CFG_VERSION || blob[3] < 1u || blob[3] > G7_REMAP_PROFILES) {
        return -1;
    }
    if (rd16(blob + 4) != len) {
        return -2;
    }
    if (rd16(blob + 6) != g7_cfg_crc(blob, len)) {
        return -3;
    }
    if (blob[8] >= blob[3]) {
        return -4;
    }
    int end = walk(blob, len, blob[3]);
    if (end >= 0 && blob[2] >= 3u) {
        end = walk_macros(blob, len, (unsigned)end);
    }
    if (end < 0) {
        return end;
    }
    if ((unsigned)end != len) {
        return -2;
    }
    return blob[3];
}

int g7_cfg_macros(const uint8_t *blob, unsigned len, g7_rmacro_t out[G7_MACROS])
{
    for (unsigned m = 0; m < G7_MACROS; m++) {
        out[m].step = 0;
        out[m].n = 0;
        out[m].mode = G7_MMODE_ONCE;
        out[m].total = 0;
    }
    int np = g7_cfg_validate(blob, len);
    if (np < 0) {
        return np;
    }
    if (blob[2] < 3u) {
        return 0;
    }
    unsigned off = (unsigned)walk(blob, len, (unsigned)np);
    unsigned cnt = blob[off++];
    for (unsigned m = 0; m < cnt; m++) {
        unsigned n = blob[off + 1u];
        out[m].mode = blob[off];
        out[m].n = (uint8_t)n;
        out[m].total = rd16(blob + off + 3u);
        off += G7_MACRO_HDR + blob[off + 2u];
        out[m].step = blob + off;
        for (unsigned k = 0; k < n; k++, off += G7_MACRO_STEP) {
            uint32_t dur = rd16(blob + off + 6);
            uint32_t end = rd16(blob + off + 4) + (dur ? dur : 1u);
            if (end > out[m].total) {
                out[m].total = end;
            }
        }
    }
    return (int)cnt;
}

void g7_rprofile_identity(g7_rprofile_t *p)
{
    for (unsigned k = 0; k < 4u; k++) {
        p->shift_trig[k] = G7_REMAP_NONE_IN;
        p->shift_mode[k] = 0;
    }
    for (unsigned l = 0; l < G7_REMAP_LAYERS; l++) {
        for (unsigned i = 0; i < G7_BTN_COUNT; i++) {
            g7_rcell_t *c = &p->cell[l][i];
            c->set = 0;
            c->flags = 0;
            for (unsigned a = 0; a < G7_ACT_COUNT; a++) {
                c->b[a].kind = G7_RK_NONE;
                c->b[a].code = 0;
            }
            if (l == 0u) {
                c->set = 1u << G7_ACT_TAP;
                c->b[G7_ACT_TAP].kind = G7_RK_PAD;
                c->b[G7_ACT_TAP].code = (uint16_t)i;
            }
        }
    }
    p->gyro.mode = G7_GYRO_OFF; p->gyro.act = 0; p->gyro.btn = G7_REMAP_NONE_IN;
    p->gyro.space = 0; p->gyro.p1 = 25; p->gyro.p2 = 20; p->gyro.p3 = 6;
    p->gyro.p4 = 75; p->gyro.flags = 0; p->gyro.p5 = 80; p->gyro.p6 = 15;
}

int g7_cfg_compile(const uint8_t *blob, unsigned len, unsigned idx, g7_rprofile_t *out)
{
    int np = g7_cfg_validate(blob, len);
    if (np < 0) {
        return np;
    }
    if (idx >= (unsigned)np) {
        return -6;
    }
    int start = walk(blob, len, idx);           /* offset of profile idx */
    if (start < 0) {
        return start;
    }
    g7_rprofile_identity(out);
    for (unsigned i = 0; i < G7_BTN_COUNT; i++) {          /* L0 = what is sent */
        out->cell[0][i].set = 0;
        out->cell[0][i].b[G7_ACT_TAP].kind = G7_RK_NONE;
        out->cell[0][i].b[G7_ACT_TAP].code = 0;
    }
    const uint8_t *p = blob + start;
    for (unsigned k = 0; k < 4u; k++) {
        out->shift_trig[k] = p[k];
        out->shift_mode[k] = p[4u + k];
    }
    unsigned n = rd16(p + 8);
    p += G7_CFG_PROF_HDR;
    for (unsigned e = 0; e < n; e++, p += G7_CFG_ENTRY) {
        g7_rcell_t *c = &out->cell[p[0]][p[1]];
        unsigned a = p[2] & 3u;
        c->set |= (uint8_t)(1u << a);
        c->flags |= (uint8_t)(((p[2] & 0x10u) ? G7_CELL_TURBO : 0u) |
                              ((p[2] & 0x20u) ? G7_CELL_LATCH : 0u));
        c->b[a].kind = p[3];
        c->b[a].code = rd16(p + 4);
    }
    if (blob[2] >= 2u) {
        out->gyro.mode = p[0]; out->gyro.act = p[1]; out->gyro.btn = p[2];
        out->gyro.space = p[3]; out->gyro.p1 = p[4]; out->gyro.p2 = p[5];
        out->gyro.p3 = p[6]; out->gyro.p4 = p[7]; out->gyro.flags = p[8];
        out->gyro.p5 = p[9]; out->gyro.p6 = p[10];      /* p5 0 = 80 deg/s, p6 0 = no smoothing */
    }
    return 0;
}

/* ---- Runtime ------------------------------------------------------------ */

void g7_remap_init(g7_remap_t *r)
{
    for (unsigned i = 0; i < G7_BTN_COUNT; i++) {
        g7_rkey_t *k = &r->key[i];
        k->phase = PH_IDLE;
        k->layer = 0;
        k->toggled = 0;
        k->latched = 0;
        k->prev_eff = 0;
        k->t0 = 0;
        k->pulse_until = 0;
    }
    r->prev_buttons = 0;
    r->shift_hold = 0;
    r->shift_tog = 0;
    r->bind_hold = 0;
    r->as_key = 0;
    r->layer = 0;
    r->events = 0;
    r->greq = 0;
    r->unsupported = 0;
    for (unsigned m = 0; m < G7_MACROS; m++) {
        r->play[m].on = 0;
        r->play[m].t0 = 0;
        r->play[m].last = -1;
    }
    r->mac_level = 0;
    r->mac_prev = 0;
    r->cur_now = 0;
    r->cur_valid = 0;
    r->cur_frac = 0;
    r->cur_step = 0;
}

static const g7_rcell_t *cell_at(const g7_remap_t *r, unsigned layer, unsigned i)
{
    const g7_rcell_t *c = &r->prof.cell[layer][i];
    if (layer != 0u && c->set == 0u) {
        c = &r->prof.cell[0][i];
    }
    return c;
}

/* Layer (1-4) that input i turns on, or 0. */
static unsigned own_layer(const g7_remap_t *r, unsigned i)
{
    for (unsigned k = 0; k < 4u; k++) {
        if (r->prof.shift_trig[k] == i) {
            return k + 1u;
        }
    }
    return 0;
}

static int is_shift_key(const g7_remap_t *r, unsigned i)
{
    for (unsigned k = 0; k < 4u; k++) {
        if (r->prof.shift_trig[k] == i) {
            return 1;
        }
    }
    return 0;
}

/* The plain identity trigger cell keeps the analog value. */
static int trigger_plain(const g7_rcell_t *c, unsigned i)
{
    return c->set == (1u << G7_ACT_TAP) && c->flags == 0u &&
           c->b[G7_ACT_TAP].kind == G7_RK_PAD && c->b[G7_ACT_TAP].code == i;
}

static void fire(g7_rkey_t *k, const g7_rcell_t *c, unsigned a)
{
    if ((c->flags & G7_CELL_LATCH) && (c->set & (1u << a))) {
        k->latched ^= (uint8_t)(1u << a);
    }
}

static void add_key(g7_output_t *o, uint16_t code)
{
    uint8_t usage = (uint8_t)(code & 0xFFu);
    o->kbd_modifiers |= (uint8_t)(code >> 8);          /* Shift+1 = '!', Ctrl+C, ... */
    if (usage >= 0xE0u && usage <= 0xE7u) {
        o->kbd_modifiers |= (uint8_t)(1u << (usage - 0xE0u));
        return;
    }
    if (usage == 0u) {
        return;
    }
    for (unsigned j = 0; j < o->kbd_key_count; j++) {
        if (o->kbd_keys[j] == usage) {
            return;
        }
    }
    if (o->kbd_key_count < sizeof(o->kbd_keys)) {
        o->kbd_keys[o->kbd_key_count++] = (uint8_t)usage;
    }
}

static void add_consumer(g7_output_t *o, uint16_t usage)
{
    for (unsigned j = 0; j < o->consumer_count; j++) {
        if (o->consumer[j] == usage) {
            return;
        }
    }
    if (o->consumer_count < 2u) {
        o->consumer[o->consumer_count++] = usage;
    }
}

static void apply(g7_remap_t *r, const g7_rbind_t *b, int rising, uint8_t *bind_hold,
                  g7_output_t *o)
{
    uint16_t c = b->code;
    switch (b->kind) {
    case G7_RK_PAD:
        if (c < G7_BTN_COUNT) {
            o->gamepad_buttons |= G7_BIT(c);
            if (c == G7_BTN_LT) o->lt = 255;
            if (c == G7_BTN_RT) o->rt = 255;
        } else {
            switch (c) {
            case G7_PAD_LS_UP:    o->ly = 2047;  break;
            case G7_PAD_LS_DOWN:  o->ly = -2048; break;
            case G7_PAD_LS_LEFT:  o->lx = -2048; break;
            case G7_PAD_LS_RIGHT: o->lx = 2047;  break;
            case G7_PAD_RS_UP:    o->ry = 2047;  break;
            case G7_PAD_RS_DOWN:  o->ry = -2048; break;
            case G7_PAD_RS_LEFT:  o->rx = -2048; break;
            default:              o->rx = 2047;  break;
            }
        }
        break;
    case G7_RK_KBD:
        add_key(o, c);
        break;
    case G7_RK_MSE:
        if (c >= G7_MSE_LEFT && c <= G7_MSE_FORWARD) {
            o->mouse_buttons |= (uint8_t)(1u << (c - G7_MSE_LEFT));
        } else if (c == G7_MSE_WHEEL_UP || c == G7_MSE_WHEEL_DOWN) {
            if (rising) {
                o->wheel = (int8_t)(o->wheel + (c == G7_MSE_WHEEL_UP ? 1 : -1));
            }
        } else if (c == G7_MSE_CUR_UP) {
            o->mouse_dy = (int16_t)(o->mouse_dy - r->cur_step);
        } else if (c == G7_MSE_CUR_DOWN) {
            o->mouse_dy = (int16_t)(o->mouse_dy + r->cur_step);
        } else if (c == G7_MSE_CUR_LEFT) {
            o->mouse_dx = (int16_t)(o->mouse_dx - r->cur_step);
        } else if (c == G7_MSE_CUR_RIGHT) {
            o->mouse_dx = (int16_t)(o->mouse_dx + r->cur_step);
        } else if (c == G7_MSE_SNIPER) {
            r->greq |= G7_GREQ_SNIPER;
        } else if (c == G7_MSE_GYRO_CLUTCH) {
            r->greq |= G7_GREQ_CLUTCH;
        } else if (c == G7_MSE_GYRO_ENABLE) {
            r->greq |= G7_GREQ_ENABLE;
        } else if (rising) {
            r->greq |= G7_GREQ_RECENTER;        /* G7_MSE_GYRO_RECENTER */
        }
        break;
    case G7_RK_MEDIA:
        add_consumer(o, c);
        break;
    case G7_RK_SHIFT: {
        uint8_t bit = (uint8_t)(1u << ((c & 0xFFu) - 1u));
        if (c & 0x100u) {
            if (rising) r->shift_tog ^= bit;
        } else {
            *bind_hold |= bit;
        }
        break;
    }
    case G7_RK_MACRO:
        if (c < G7_MACROS) r->mac_level |= (uint8_t)(1u << c);
        break;
    case G7_RK_SYS:
        if (rising) {
            r->events |= (c == G7_SYS_PROFILE_CYCLE) ? G7_REMAP_EV_PROFILE_CYCLE
                                                     : G7_REMAP_EV_HAIR_TOGGLE;
        }
        break;
    default:
        break;
    }
}

static int before(uint32_t now, uint32_t until)
{
    return (int32_t)(until - now) > 0;
}

static int32_t clampi(int32_t v, int32_t lo, int32_t hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

/* Output macro m for the ms slots a+1 .. b since its cycle start: the steps
 * that started in them, plus those down at `now` (-1: none, past the end).
 * A MOVE step adds its share of the counts for those slots, so the shares of
 * all ticks add up to exactly the step's amount. */
static void macro_window(g7_remap_t *r, const g7_rmacro_t *m, int32_t a, int32_t b,
                         int32_t now, g7_output_t *o)
{
    uint8_t unused = 0;
    for (unsigned k = 0; k < m->n; k++) {
        const uint8_t *q = m->step + k * G7_MACRO_STEP;
        int32_t st = rd16(q + 4), du = rd16(q + 6);
        int32_t en = st + (du ? du : 1);
        uint16_t code = rd16(q + 2);
        if (q[0] == G7_MK_MOVE_X || q[0] == G7_MK_MOVE_Y) {
            if (st > b || en <= a + 1) {
                continue;
            }
            int32_t amt = (int16_t)code;
            int32_t lo = clampi(a + 1, st, en), hi = clampi(b + 1, st, en);
            int32_t d = amt * (hi - st) / (en - st) - amt * (lo - st) / (en - st);
            if (q[0] == G7_MK_MOVE_X) {
                o->mouse_dx = (int16_t)(o->mouse_dx + d);
            } else {
                o->mouse_dy = (int16_t)(o->mouse_dy + d);
            }
            continue;
        }
        int started = st > a && st <= b, down = now >= st && now < en;
        if (!started && !down) {
            continue;
        }
        g7_rbind_t bd;
        bd.kind = q[0];
        bd.code = code;
        apply(r, &bd, started, &unused, o);
    }
}

static void macros_tick(g7_remap_t *r, uint32_t now, g7_output_t *o)
{
    uint8_t level = r->mac_level, rise = (uint8_t)(level & ~r->mac_prev);
    r->mac_prev = level;
    for (unsigned m = 0; m < G7_MACROS; m++) {
        const g7_rmacro_t *mc = &r->mac[m];
        g7_mplay_t *p = &r->play[m];
        int held = (level >> m) & 1, edge = (rise >> m) & 1;
        if (mc->n == 0u) {
            if (edge) r->unsupported++;
            p->on = 0;
            continue;
        }
        if (edge) {
            if (mc->mode == G7_MMODE_TOGGLE_LOOP && p->on) {
                p->on = 0;
                continue;
            }
            if (!(mc->mode == G7_MMODE_COMPLETE && p->on)) {
                p->on = 1;
                p->t0 = now;
                p->last = -1;
            }
        }
        if (!p->on) {
            continue;
        }
        if (!held && (mc->mode == G7_MMODE_ONCE || mc->mode == G7_MMODE_HOLD_LOOP)) {
            p->on = 0;
            continue;
        }
        int32_t rel = (int32_t)(now - p->t0), total = (int32_t)mc->total;
        if (rel < total) {
            macro_window(r, mc, p->last, rel, rel, o);
            p->last = rel;
            continue;
        }
        macro_window(r, mc, p->last, total - 1, -1, o);        /* end of this cycle */
        if (mc->mode == G7_MMODE_ONCE || mc->mode == G7_MMODE_COMPLETE) {
            p->on = 0;
            continue;
        }
        uint32_t cycles = (uint32_t)rel / (uint32_t)total;      /* loop: next cycle */
        p->t0 += cycles * (uint32_t)total;
        rel -= (int32_t)(cycles * (uint32_t)total);
        macro_window(r, mc, -1, rel, rel, o);
        p->last = rel;
    }
}

void g7_remap_tick(g7_remap_t *r, uint32_t now, const g7_input_t *in, g7_output_t *o)
{
    uint32_t p = in->buttons, pp = r->prev_buttons;
    uint8_t bind_hold = 0;

    r->events = 0;
    r->greq = 0;
    r->mac_level = 0;
    /* Cursor keys move G7_REMAP_CURSOR counts per 10 ms of elapsed time, so
     * their speed does not depend on the loop rate (notes/30). */
    {
        uint32_t dt = r->cur_valid ? now - r->cur_now : 10u;
        if (dt > 50u) {
            dt = 50u;
        }
        uint32_t acc = r->cur_frac + (uint32_t)G7_REMAP_CURSOR * dt;
        r->cur_now = now;
        r->cur_valid = 1u;
        r->cur_step = (int16_t)(acc / 10u);
        r->cur_frac = (uint8_t)(acc % 10u);
    }
    o->gamepad_buttons = 0;
    o->kbd_modifiers = 0;
    o->kbd_key_count = 0;
    for (unsigned j = 0; j < sizeof(o->kbd_keys); j++) o->kbd_keys[j] = 0;
    o->mouse_buttons = 0;
    o->mouse_dx = 0;
    o->mouse_dy = 0;
    o->wheel = 0;
    o->consumer[0] = o->consumer[1] = 0;
    o->consumer_count = 0;
    o->lx = in->lx;
    o->ly = in->ly;
    o->rx = in->rx;
    o->ry = in->ry;
    o->lt = 0;
    o->rt = 0;

    /* Shift trigger keys (from the profile's swap-set table). */
    for (unsigned k = 0; k < 4u; k++) {
        uint8_t t = r->prof.shift_trig[k];
        uint8_t bit = (uint8_t)(1u << k);
        if (t >= G7_BTN_COUNT) {
            continue;
        }
        /* Pressed while another layer is on (r->layer is still last tick's) that binds this
         * button: the press is that binding, not this set's shift. */
        if ((p & G7_BIT(t)) && !(pp & G7_BIT(t)) && r->layer != 0u && r->layer != k + 1u &&
            r->prof.cell[r->layer][t].set != 0u) {
            r->as_key |= G7_BIT(t);
        }
        if (r->as_key & G7_BIT(t)) {
            continue;
        }
        if (r->prof.shift_mode[k] == 0u) {
            r->shift_hold = (uint8_t)((p & G7_BIT(t)) ? (r->shift_hold | bit)
                                                      : (r->shift_hold & ~bit));
        } else if ((p & G7_BIT(t)) && !(pp & G7_BIT(t))) {
            r->shift_tog ^= bit;
        }
    }
    uint8_t act = (uint8_t)(r->shift_hold | r->shift_tog | r->bind_hold);
    r->layer = 0;
    for (unsigned k = 4u; k-- > 0u;) {
        if (act & (1u << k)) {
            r->layer = (uint8_t)(k + 1u);
            break;
        }
    }

    for (unsigned i = 0; i < G7_BTN_COUNT; i++) {
        g7_rkey_t *k = &r->key[i];
        int down = (p & G7_BIT(i)) != 0;
        int was = (pp & G7_BIT(i)) != 0;

        /* A shift button bound in its own layer does that binding while it holds the layer
         * (e.g. L4 = SHIFT2 holding Ctrl+Alt); otherwise it does nothing else. */
        unsigned own = (r->as_key & G7_BIT(i)) ? 0u : own_layer(r, i);
        if (own && r->prof.cell[own][i].set == 0u) {
            k->phase = PH_IDLE;
            k->prev_eff = 0;
            continue;
        }
        if ((i == G7_BTN_LT || i == G7_BTN_RT) && !is_shift_key(r, i) &&
            trigger_plain(cell_at(r, r->layer, i), i) &&
            (k->phase == PH_IDLE && k->toggled == 0u && k->latched == 0u &&
             !before(now, k->pulse_until))) {
            uint8_t v = (i == G7_BTN_LT) ? in->lt : in->rt;
            if (i == G7_BTN_LT) { if (v > o->lt) o->lt = v; }
            else if (v > o->rt) o->rt = v;
            if (down) o->gamepad_buttons |= G7_BIT(i);
            k->layer = r->layer;
            continue;
        }

        if (down && !was) {
            const g7_rcell_t *c0;
            if (k->phase != PH_WAIT_DBL) {
                k->layer = own ? (uint8_t)own : r->layer;
            }
            c0 = cell_at(r, k->layer, i);
            if (c0->set & (1u << G7_ACT_TOGGLE)) {
                k->toggled ^= 1u;
                fire(k, c0, G7_ACT_TOGGLE);
            }
            int simple = (c0->set & ((1u << G7_ACT_HOLD) | (1u << G7_ACT_DBL))) == 0u;
            if (k->phase == PH_WAIT_DBL && (c0->set & (1u << G7_ACT_DBL))) {
                k->phase = PH_DBL_HELD;
                fire(k, c0, G7_ACT_DBL);
            } else if (simple) {
                k->phase = PH_HELD_TAP;
                fire(k, c0, G7_ACT_TAP);
            } else {
                k->phase = PH_DECIDE;
                k->t0 = now;
            }
        }
        const g7_rcell_t *c = cell_at(r, k->layer, i);
        if (down) {
            if (k->phase == PH_DECIDE && (uint32_t)(now - k->t0) >= G7_REMAP_HOLD_MS) {
                if (c->set & (1u << G7_ACT_HOLD)) {
                    k->phase = PH_HELD_HOLD;
                    fire(k, c, G7_ACT_HOLD);
                } else {
                    k->phase = PH_HELD_TAP;
                    fire(k, c, G7_ACT_TAP);
                }
            }
        } else if (was) {
            if (k->phase == PH_DECIDE) {
                if (c->set & (1u << G7_ACT_DBL)) {
                    k->phase = PH_WAIT_DBL;
                    k->t0 = now;
                } else {
                    k->phase = PH_IDLE;
                    k->pulse_until = now + G7_REMAP_PULSE_MS;
                    fire(k, c, G7_ACT_TAP);
                }
            } else if (k->phase != PH_WAIT_DBL) {
                k->phase = PH_IDLE;
            }
        } else if (k->phase == PH_WAIT_DBL && (uint32_t)(now - k->t0) >= G7_REMAP_DBL_MS) {
            k->phase = PH_IDLE;
            k->pulse_until = now + G7_REMAP_PULSE_MS;
            fire(k, c, G7_ACT_TAP);
        }

        uint8_t eff = 0;
        if (k->phase == PH_HELD_TAP || before(now, k->pulse_until)) eff |= 1u << G7_ACT_TAP;
        if (k->phase == PH_HELD_HOLD) eff |= 1u << G7_ACT_HOLD;
        if (k->phase == PH_DBL_HELD) eff |= 1u << G7_ACT_DBL;
        if (k->toggled) eff |= 1u << G7_ACT_TOGGLE;
        eff = (uint8_t)((eff | k->latched) & c->set);
        if ((c->flags & G7_CELL_TURBO) && ((now / (G7_REMAP_TURBO_MS / 2u)) & 1u)) {
            eff = 0;
        }
        uint8_t rising = (uint8_t)(eff & ~k->prev_eff);
        k->prev_eff = eff;
        for (unsigned a = 0; a < G7_ACT_COUNT; a++) {
            if (eff & (1u << a)) {
                apply(r, &c->b[a], (rising >> a) & 1u, &bind_hold, o);
            }
        }
        if (!down && k->phase == PH_IDLE && !before(now, k->pulse_until) && !k->toggled &&
            !k->latched) {
            r->as_key &= ~G7_BIT(i);                  /* done: a shift button again */
        }
    }
    macros_tick(r, now, o);
    r->bind_hold = bind_hold;
    r->prev_buttons = p;
}
