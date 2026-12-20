#include "g7_engine.h"

#define G7_MACRO_DEFAULT_TAP_MS 10u

static void zero_bytes(void *p, unsigned n)
{
    uint8_t *b = (uint8_t *)p;
    for (unsigned i = 0; i < n; i++) {
        b[i] = 0;
    }
}

/* ---- Key action constructors -------------------------------------------- */

g7_key_action_t g7_key_basic(uint8_t target, uint16_t code)
{
    g7_key_action_t a;
    zero_bytes(&a, sizeof(a));
    a.kind = G7_KEY_BASIC;
    a.tap.kind = target;
    a.tap.code = code;
    return a;
}

g7_key_action_t g7_key_mo(uint8_t layer)
{
    g7_key_action_t a;
    zero_bytes(&a, sizeof(a));
    a.kind = G7_KEY_MO;
    a.layer = layer;
    return a;
}

g7_key_action_t g7_key_tg(uint8_t layer)
{
    g7_key_action_t a;
    zero_bytes(&a, sizeof(a));
    a.kind = G7_KEY_TG;
    a.layer = layer;
    return a;
}

g7_key_action_t g7_key_lt(uint8_t layer, uint8_t tap_target, uint16_t tap_code)
{
    g7_key_action_t a;
    zero_bytes(&a, sizeof(a));
    a.kind = G7_KEY_LT;
    a.layer = layer;
    a.tap.kind = tap_target;
    a.tap.code = tap_code;
    return a;
}

g7_key_action_t g7_key_mt(uint8_t hold_target, uint16_t hold_code,
                          uint8_t tap_target, uint16_t tap_code)
{
    g7_key_action_t a;
    zero_bytes(&a, sizeof(a));
    a.kind = G7_KEY_MT;
    a.hold.kind = hold_target;
    a.hold.code = hold_code;
    a.tap.kind = tap_target;
    a.tap.code = tap_code;
    return a;
}

g7_key_action_t g7_key_oneshot(uint8_t mod_usage)
{
    g7_key_action_t a;
    zero_bytes(&a, sizeof(a));
    a.kind = G7_KEY_ONESHOT;
    a.tap.kind = G7_TARGET_KEYBOARD;
    a.tap.code = (uint16_t)(0x0700u + mod_usage);
    return a;
}

g7_key_action_t g7_key_macro(uint8_t macro_index)
{
    g7_key_action_t a;
    zero_bytes(&a, sizeof(a));
    a.kind = G7_KEY_MACRO;
    a.layer = macro_index;
    return a;
}

/* ---- Output helpers ------------------------------------------------------ */

static void kbd_add(g7_output_t *out, uint8_t usage)
{
    if (usage == 0) {
        return;
    }
    for (unsigned i = 0; i < out->kbd_key_count; i++) {
        if (out->kbd_keys[i] == usage) {
            return;
        }
    }
    if (out->kbd_key_count < 10u) {
        out->kbd_keys[out->kbd_key_count++] = usage;
    }
}

static void consumer_add(g7_output_t *out, uint16_t usage)
{
    if (usage == 0) {
        return;
    }
    for (unsigned i = 0; i < out->consumer_count; i++) {
        if (out->consumer[i] == usage) {
            return;
        }
    }
    if (out->consumer_count < 2u) {
        out->consumer[out->consumer_count++] = usage;
    }
}

/* Apply the continuous part of a basic binding to a report. */
static void binding_apply(g7_output_t *out, const g7_binding_t *b)
{
    switch ((g7_target_kind_t)b->kind) {
    case G7_TARGET_GAMEPAD:
        if (b->code < 32u) {
            out->gamepad_buttons |= G7_BIT(b->code);
        }
        break;
    case G7_TARGET_KEYBOARD:
        if ((b->code & 0xFF00u) == 0x0700u) {
            unsigned bit = (unsigned)b->code - 0x07E0u;
            if (bit < 8u) {
                out->kbd_modifiers |= (uint8_t)(1u << bit);
            }
        } else {
            kbd_add(out, (uint8_t)b->code);
        }
        break;
    case G7_TARGET_MOUSE:
        out->mouse_buttons |= (uint8_t)(b->code & 0x1Fu);
        break;
    case G7_TARGET_CONSUMER:
        consumer_add(out, b->code);
        break;
    case G7_TARGET_MOUSE_WHEEL:
        /* Handled once on activation. */
    default:
        break;
    }
}

/* Edge-triggered part of a binding activation (wheel pulse). */
static void binding_activate(g7_engine_t *e, const g7_binding_t *b)
{
    if ((g7_target_kind_t)b->kind == G7_TARGET_MOUSE_WHEEL) {
        if (b->code == 0xFFFFu) {
            e->wheel_pulse--;
        } else {
            e->wheel_pulse = (int8_t)(e->wheel_pulse + (int8_t)b->code);
        }
    }
}

static uint8_t mod_bit_from_binding(const g7_binding_t *b)
{
    if ((g7_target_kind_t)b->kind != G7_TARGET_KEYBOARD) {
        return 0;
    }
    if ((b->code & 0xFF00u) != 0x0700u) {
        return 0;
    }
    unsigned bit = (unsigned)b->code - 0x07E0u;
    if (bit >= 8u) {
        return 0;
    }
    return (uint8_t)(1u << bit);
}

/* ---- Layer lookup -------------------------------------------------------- */

int g7_engine_layer_active(const g7_engine_t *e, uint8_t layer)
{
    if (layer >= G7_ENGINE_LAYERS) {
        return 0;
    }
    if (layer == e->default_layer) {
        return 1;
    }
    if (e->layer_toggle_mask & (1u << layer)) {
        return 1;
    }
    for (unsigned i = 0; i < G7_BTN_COUNT; i++) {
        const g7_engine_key_t *st = &e->state[i];
        if (!st->active || st->phase != G7_PH_HOLD_ACTIVE) {
            continue;
        }
        if ((st->act.kind == G7_KEY_MO || st->act.kind == G7_KEY_LT) &&
            st->act.layer == layer) {
            return 1;
        }
    }
    return 0;
}

static g7_key_action_t lookup_action(const g7_engine_t *e, uint8_t key)
{
    for (int l = (int)G7_ENGINE_LAYERS - 1; l >= 0; l--) {
        if (!g7_engine_layer_active(e, (uint8_t)l)) {
            continue;
        }
        if (e->keys[l][key].kind != G7_KEY_NONE) {
            return e->keys[l][key];
        }
    }
    g7_key_action_t none;
    zero_bytes(&none, sizeof(none));
    none.kind = G7_KEY_NONE;
    return none;
}

/* ---- Macro execution ----------------------------------------------------- */

int g7_engine_macro_running(const g7_engine_t *e)
{
    return e->macro_active != 0;
}

static void start_macro(g7_engine_t *e, uint8_t idx, uint32_t now)
{
    if (idx >= G7_ENGINE_MACROS || e->macro_count[idx] == 0u) {
        return;
    }
    e->macro_active = 1;
    e->macro_idx = idx;
    e->macro_step = 0;
    e->macro_next_ms = now;
    e->macro_release_pending = 0;
    e->macro_binding_active = 0;
    zero_bytes(&e->macro_binding, sizeof(e->macro_binding));
}

static void macro_tick(g7_engine_t *e, uint32_t now)
{
    if (!e->macro_active) {
        return;
    }
    if (e->macro_release_pending) {
        if ((int32_t)(now - e->macro_release_ms) < 0) {
            return;
        }
        e->macro_release_pending = 0;
        e->macro_binding_active = 0;
        if (e->macro_step >= e->macro_count[e->macro_idx]) {
            e->macro_active = 0;
            return;
        }
        /* Give the release a tick of its own before the next step. */
        return;
    }
    if (e->macro_step >= e->macro_count[e->macro_idx]) {
        e->macro_active = 0;
        e->macro_binding_active = 0;
        return;
    }
    if ((int32_t)(now - e->macro_next_ms) < 0) {
        return;
    }
    const g7_macro_step_t *step = &e->macros[e->macro_idx][e->macro_step];
    switch ((g7_macro_step_kind_t)step->kind) {
    case G7_MACRO_DOWN:
        e->macro_binding = step->binding;
        e->macro_binding_active = 1;
        binding_activate(e, &step->binding);
        e->macro_step++;
        e->macro_next_ms = now;
        break;
    case G7_MACRO_UP:
        e->macro_binding_active = 0;
        e->macro_step++;
        e->macro_next_ms = now;
        break;
    case G7_MACRO_TAP: {
        e->macro_binding = step->binding;
        e->macro_binding_active = 1;
        binding_activate(e, &step->binding);
        uint32_t hold = step->delay_ms ? step->delay_ms : G7_MACRO_DEFAULT_TAP_MS;
        e->macro_release_pending = 1;
        e->macro_release_ms = now + hold;
        e->macro_next_ms = now + hold;
        e->macro_step++;
        break;
    }
    case G7_MACRO_DELAY: {
        uint32_t wait = step->delay_ms ? step->delay_ms : G7_MACRO_DEFAULT_TAP_MS;
        e->macro_step++;
        e->macro_next_ms = now + wait;
        break;
    }
    default:
        e->macro_step++;
        e->macro_next_ms = now;
        break;
    }
}

/* ---- Combos -------------------------------------------------------------- */

static int key_in_any_combo(const g7_engine_t *e, uint8_t key)
{
    uint32_t bit = G7_BIT(key);
    for (unsigned i = 0; i < G7_ENGINE_COMBOS; i++) {
        uint32_t keys = e->combos[i].keys;
        if (keys != 0 && (keys & bit) != 0) {
            return 1;
        }
    }
    return 0;
}

static uint16_t key_combo_term(const g7_engine_t *e, uint8_t key)
{
    uint32_t bit = G7_BIT(key);
    uint16_t term = 0;
    for (unsigned i = 0; i < G7_ENGINE_COMBOS; i++) {
        const g7_engine_combo_t *c = &e->combos[i];
        if (c->keys == 0 || (c->keys & bit) == 0) {
            continue;
        }
        uint16_t t = c->term_ms ? c->term_ms : e->combo_term_ms;
        if (t > term) {
            term = t;
        }
    }
    return term;
}

static void begin_action(g7_engine_t *e, uint8_t key, uint32_t now, uint32_t press_ms);

static int try_complete_combo(g7_engine_t *e, uint32_t now)
{
    (void)now;
    for (unsigned idx = 0; idx < G7_ENGINE_COMBOS; idx++) {
        const g7_engine_combo_t *c = &e->combos[idx];
        if (c->keys == 0) {
            continue;
        }
        int ok = 1;
        uint32_t tmin = 0, tmax = 0;
        int first = 1;
        for (unsigned k = 0; k < G7_BTN_COUNT; k++) {
            if ((c->keys & G7_BIT(k)) == 0) {
                continue;
            }
            const g7_engine_key_t *st = &e->state[k];
            if (!st->active || st->phase != G7_PH_COMBO_PENDING) {
                ok = 0;
                break;
            }
            if (first || (int32_t)(st->press_ms - tmin) < 0) {
                tmin = st->press_ms;
            }
            if (first || (int32_t)(st->press_ms - tmax) > 0) {
                tmax = st->press_ms;
            }
            first = 0;
        }
        if (!ok || first) {
            continue;
        }
        uint16_t term = c->term_ms ? c->term_ms : e->combo_term_ms;
        if ((uint32_t)(tmax - tmin) > term) {
            continue;
        }
        e->active_combo = (int8_t)idx;
        for (unsigned k = 0; k < G7_BTN_COUNT; k++) {
            if ((c->keys & G7_BIT(k)) != 0) {
                e->state[k].phase = G7_PH_COMBO_CONSUMED;
            }
        }
        binding_activate(e, &c->action);
        return 1;
    }
    return 0;
}

/* ---- Per-key state machine ----------------------------------------------- */

static void resolve_hold(g7_engine_t *e, uint8_t key)
{
    g7_engine_key_t *st = &e->state[key];
    if (st->act.kind == G7_KEY_MT) {
        binding_activate(e, &st->act.hold);
    }
    st->phase = G7_PH_HOLD_ACTIVE;
}

static void arm_oneshot(g7_engine_t *e, const g7_binding_t *tap)
{
    uint8_t bit = mod_bit_from_binding(tap);
    if (bit != 0) {
        e->oneshot_mods |= bit;
    }
}

static void toggle_layer(g7_engine_t *e, uint8_t layer)
{
    if (layer >= G7_ENGINE_LAYERS || layer == e->default_layer) {
        return;
    }
    e->layer_toggle_mask ^= (uint8_t)(1u << layer);
}

static void begin_action(g7_engine_t *e, uint8_t key, uint32_t now, uint32_t press_ms)
{
    g7_engine_key_t *st = &e->state[key];
    const g7_key_action_t *act = &st->act;

    switch ((g7_key_kind_t)act->kind) {
    case G7_KEY_BASIC:
        st->phase = G7_PH_TAP_HELD;
        binding_activate(e, &act->tap);
        break;
    case G7_KEY_MO:
        st->phase = G7_PH_HOLD_ACTIVE;
        break;
    case G7_KEY_TG:
        st->phase = G7_PH_HOLD_ACTIVE;
        toggle_layer(e, act->layer);
        break;
    case G7_KEY_LT:
    case G7_KEY_MT:
        st->phase = G7_PH_DEFER_TAP_HOLD;
        st->press_ms = press_ms;
        if ((uint32_t)(now - press_ms) >= e->tapping_term_ms) {
            resolve_hold(e, key);
        }
        break;
    case G7_KEY_ONESHOT:
        st->phase = G7_PH_TAP_HELD;
        arm_oneshot(e, &act->tap);
        break;
    case G7_KEY_MACRO:
        st->phase = G7_PH_TAP_HELD;
        start_macro(e, act->layer, now);
        break;
    case G7_KEY_NONE:
    default:
        st->phase = G7_PH_IDLE;
        break;
    }
}

/* Emit the tap action of a deferred (combo-pending) key that was released
 * before its combo completed.  The key is no longer physically active. */
static void emit_deferred_tap(g7_engine_t *e, uint8_t key, uint32_t now)
{
    g7_engine_key_t *st = &e->state[key];
    const g7_key_action_t *act = &st->act;
    st->active = 0;

    switch ((g7_key_kind_t)act->kind) {
    case G7_KEY_BASIC:
        st->phase = G7_PH_TAP_HELD;
        st->auto_release = 1;
        st->press_ms = now;
        binding_activate(e, &act->tap);
        break;
    case G7_KEY_LT:
    case G7_KEY_MT:
        st->phase = G7_PH_TAP_HELD;
        st->auto_release = 1;
        st->press_ms = now;
        binding_activate(e, &act->tap);
        break;
    case G7_KEY_ONESHOT:
        arm_oneshot(e, &act->tap);
        st->phase = G7_PH_IDLE;
        break;
    case G7_KEY_TG:
        toggle_layer(e, act->layer);
        st->phase = G7_PH_IDLE;
        break;
    case G7_KEY_MACRO:
        start_macro(e, act->layer, now);
        st->phase = G7_PH_IDLE;
        break;
    case G7_KEY_MO:
    case G7_KEY_NONE:
    default:
        st->phase = G7_PH_IDLE;
        break;
    }
    st->latched_mods = 0;
}

static void process_press(g7_engine_t *e, uint32_t now, uint8_t key)
{
    if (key >= G7_BTN_COUNT) {
        return;
    }
    g7_engine_key_t *st = &e->state[key];
    if (st->active) {
        return;
    }

    /* Another key pressed while a tap-hold is undecided resolves it as hold
     * (retro tapping): the new key sees the activated layer/modifier. */
    for (unsigned j = 0; j < G7_BTN_COUNT; j++) {
        g7_engine_key_t *other = &e->state[j];
        if (other->active && other->phase == G7_PH_DEFER_TAP_HOLD) {
            resolve_hold(e, (uint8_t)j);
        }
    }

    st->active = 1;
    st->press_ms = now;
    st->auto_release = 0;
    st->latched_mods = 0;
    st->act = lookup_action(e, key);

    /* One-shot modifiers apply to the next key press. */
    if (st->act.kind != G7_KEY_ONESHOT && e->oneshot_mods != 0) {
        st->latched_mods = e->oneshot_mods;
        e->oneshot_mods = 0;
    }

    if (key_in_any_combo(e, key)) {
        st->phase = G7_PH_COMBO_PENDING;
        try_complete_combo(e, now);
        return;
    }

    begin_action(e, key, now, now);
}

static void process_release(g7_engine_t *e, uint32_t now, uint8_t key)
{
    if (key >= G7_BTN_COUNT) {
        return;
    }
    g7_engine_key_t *st = &e->state[key];
    if (!st->active) {
        return;
    }
    st->active = 0;

    switch (st->phase) {
    case G7_PH_COMBO_PENDING: {
        /* Combo cannot complete now: this key taps its individual action,
         * any other pending keys become their individual actions. */
        for (unsigned j = 0; j < G7_BTN_COUNT; j++) {
            g7_engine_key_t *o = &e->state[j];
            if (o->phase != G7_PH_COMBO_PENDING) {
                continue;
            }
            if (j == key) {
                emit_deferred_tap(e, (uint8_t)j, now);
            } else {
                o->active = 1;
                begin_action(e, (uint8_t)j, now, o->press_ms);
            }
        }
        break;
    }
    case G7_PH_COMBO_CONSUMED:
        if (e->active_combo >= 0) {
            uint32_t keys = e->combos[e->active_combo].keys;
            if ((keys & G7_BIT(key)) != 0) {
                e->active_combo = -1;
            }
        }
        st->phase = G7_PH_IDLE;
        break;
    case G7_PH_DEFER_TAP_HOLD:
        if ((uint32_t)(now - st->press_ms) >= e->tapping_term_ms) {
            /* Held long enough: the hold fired and ends with the release. */
            st->phase = G7_PH_IDLE;
        } else {
            st->phase = G7_PH_TAP_HELD;
            st->auto_release = 1;
            st->press_ms = now;
            if (st->act.kind == G7_KEY_LT || st->act.kind == G7_KEY_MT) {
                binding_activate(e, &st->act.tap);
            }
        }
        break;
    case G7_PH_TAP_HELD:
    case G7_PH_HOLD_ACTIVE:
    default:
        st->latched_mods = 0;
        st->auto_release = 0;
        st->phase = G7_PH_IDLE;
        break;
    }
}

void g7_engine_key_event(g7_engine_t *e, uint32_t now_ms, uint8_t key, int pressed)
{
    if (key >= G7_BTN_COUNT) {
        return;
    }
    if (pressed) {
        process_press(e, now_ms, key);
        e->last_buttons |= G7_BIT(key);
    } else {
        process_release(e, now_ms, key);
        e->last_buttons &= ~G7_BIT(key);
    }
    e->last_buttons_valid = 1;
}

/* ---- Timeouts ------------------------------------------------------------ */

static void resolve_expired_tapholds(g7_engine_t *e, uint32_t now)
{
    for (unsigned i = 0; i < G7_BTN_COUNT; i++) {
        g7_engine_key_t *st = &e->state[i];
        if (!st->active || st->phase != G7_PH_DEFER_TAP_HOLD) {
            continue;
        }
        if ((uint32_t)(now - st->press_ms) >= e->tapping_term_ms) {
            resolve_hold(e, (uint8_t)i);
        }
    }
}

static void resolve_expired_combos(g7_engine_t *e, uint32_t now)
{
    uint32_t pending = 0;
    for (unsigned i = 0; i < G7_BTN_COUNT; i++) {
        g7_engine_key_t *st = &e->state[i];
        if (st->active && st->phase == G7_PH_COMBO_PENDING) {
            pending |= G7_BIT(i);
        }
    }
    if (pending == 0) {
        return;
    }
    for (unsigned i = 0; i < G7_BTN_COUNT; i++) {
        if ((pending & G7_BIT(i)) == 0) {
            continue;
        }
        g7_engine_key_t *st = &e->state[i];
        if (st->phase != G7_PH_COMBO_PENDING) {
            continue;
        }
        uint16_t term = key_combo_term(e, (uint8_t)i);
        if ((uint32_t)(now - st->press_ms) >= term) {
            begin_action(e, (uint8_t)i, now, st->press_ms);
        }
    }
}

/* ---- Output computation -------------------------------------------------- */

static int16_t clamp_i16(int32_t v)
{
    if (v > 32767) {
        return 32767;
    }
    if (v < -32768) {
        return -32768;
    }
    return (int16_t)v;
}

static int32_t deadzone_axis(int32_t raw, uint16_t dz)
{
    if (raw > 2047) {
        raw = 2047;
    } else if (raw < -2048) {
        raw = -2048;
    }
    int32_t mag = raw < 0 ? -raw : raw;
    if (mag <= (int32_t)dz) {
        return 0;
    }
    mag -= dz;
    return raw < 0 ? -mag : mag;
}

static void mouse_output(g7_engine_t *e, uint32_t now, const g7_input_t *in,
                         g7_output_t *out)
{
    uint32_t dt = 0;
    if (e->time_valid) {
        dt = now - e->last_ms;
        if (dt > 100u) {
            dt = 100u; /* bound the accumulator after a long stall */
        }
    }
    e->time_valid = 1;
    e->last_ms = now;
    if (dt == 0) {
        return;
    }

    const int64_t denom = 2048LL * 1000LL;
    for (unsigned i = 0; i < G7_ENGINE_MOUSE_HOOKS; i++) {
        const g7_mouse_velocity_t *h = &e->mouse_hooks[i];
        if (!h->enabled || h->speed_cps == 0) {
            continue;
        }
        int32_t rx = 0, ry = 0;
        if (h->source == G7_MOUSE_SRC_LEFT_STICK && in != NULL) {
            rx = in->lx;
            ry = -in->ly; /* stick up -> mouse up (negative dy) */
        } else if (h->source == G7_MOUSE_SRC_RIGHT_STICK && in != NULL) {
            rx = in->rx;
            ry = -in->ry;
        } else if (h->source == G7_MOUSE_SRC_GYRO) {
            rx = e->gyro_x;
            ry = e->gyro_y;
        }
        int32_t ax = deadzone_axis(rx, h->deadzone);
        int32_t ay = deadzone_axis(ry, h->deadzone);

        int64_t fx = (int64_t)e->mouse_acc_x[i] +
                     (int64_t)ax * (int64_t)h->speed_cps * (int64_t)dt;
        int64_t fy = (int64_t)e->mouse_acc_y[i] +
                     (int64_t)ay * (int64_t)h->speed_cps * (int64_t)dt;
        int32_t dx = (int32_t)(fx / denom);
        int32_t dy = (int32_t)(fy / denom);
        e->mouse_acc_x[i] = (int32_t)(fx % denom);
        e->mouse_acc_y[i] = (int32_t)(fy % denom);

        out->mouse_dx = clamp_i16((int32_t)out->mouse_dx + dx);
        out->mouse_dy = clamp_i16((int32_t)out->mouse_dy + dy);
    }
}

static void compute_output(g7_engine_t *e, uint32_t now, const g7_input_t *in,
                           g7_output_t *out)
{
    zero_bytes(out, sizeof(*out));
    if (in != NULL) {
        out->lx = in->lx;
        out->ly = in->ly;
        out->rx = in->rx;
        out->ry = in->ry;
        out->lt = in->lt;
        out->rt = in->rt;
    }

    /* Armed one-shot modifiers show in the modifier byte and latch onto the
     * next key press (see process_press). */
    out->kbd_modifiers |= e->oneshot_mods;

    for (unsigned i = 0; i < G7_BTN_COUNT; i++) {
        const g7_engine_key_t *st = &e->state[i];
        if (st->phase == G7_PH_TAP_HELD) {
            switch ((g7_key_kind_t)st->act.kind) {
            case G7_KEY_BASIC:
            case G7_KEY_LT:
            case G7_KEY_MT:
                binding_apply(out, &st->act.tap);
                break;
            default:
                break;
            }
            out->kbd_modifiers |= st->latched_mods;
        } else if (st->phase == G7_PH_HOLD_ACTIVE) {
            if (st->act.kind == G7_KEY_MT) {
                binding_apply(out, &st->act.hold);
            }
            out->kbd_modifiers |= st->latched_mods;
        }
    }

    if (e->active_combo >= 0 && e->active_combo < (int8_t)G7_ENGINE_COMBOS) {
        binding_apply(out, &e->combos[e->active_combo].action);
    }
    if (e->macro_active && e->macro_binding_active) {
        binding_apply(out, &e->macro_binding);
    }

    if (e->wheel_pulse != 0) {
        out->wheel = (int8_t)(out->wheel + e->wheel_pulse);
        e->wheel_pulse = 0;
    }

    mouse_output(e, now, in, out);

    /* One-tick deferred taps are cleared after appearing in this report. */
    for (unsigned i = 0; i < G7_BTN_COUNT; i++) {
        g7_engine_key_t *st = &e->state[i];
        if (st->auto_release) {
            st->auto_release = 0;
            st->latched_mods = 0;
            if (st->phase == G7_PH_TAP_HELD) {
                st->phase = G7_PH_IDLE;
            }
        }
    }
}

/* ---- Public API ---------------------------------------------------------- */

void g7_engine_clear_layer(g7_engine_t *e, uint8_t layer)
{
    if (layer >= G7_ENGINE_LAYERS) {
        return;
    }
    zero_bytes(e->keys[layer], sizeof(e->keys[layer]));
}

void g7_engine_set_binding(g7_engine_t *e, uint8_t layer, uint8_t key,
                           const g7_key_action_t *act)
{
    if (layer >= G7_ENGINE_LAYERS || key >= G7_BTN_COUNT || act == NULL) {
        return;
    }
    e->keys[layer][key] = *act;
}

void g7_engine_load_profile(g7_engine_t *e, uint8_t layer,
                            const g7_profile_t *profile)
{
    if (layer >= G7_ENGINE_LAYERS || profile == NULL) {
        return;
    }
    for (unsigned i = 0; i < G7_BTN_COUNT; i++) {
        const g7_binding_t *b = &profile->bindings[i];
        g7_key_action_t a;
        zero_bytes(&a, sizeof(a));
        if (b->kind == G7_TARGET_LAYER) {
            a = g7_key_mo((uint8_t)b->code);
        } else if (b->kind == G7_TARGET_NONE) {
            a.kind = G7_KEY_NONE;
        } else {
            a.kind = G7_KEY_BASIC;
            a.tap = *b;
        }
        e->keys[layer][i] = a;
    }
}

void g7_engine_set_default_layer(g7_engine_t *e, uint8_t layer)
{
    if (layer < G7_ENGINE_LAYERS) {
        e->default_layer = layer;
    }
}

void g7_engine_set_combo(g7_engine_t *e, uint8_t index,
                         const g7_engine_combo_t *combo)
{
    if (index >= G7_ENGINE_COMBOS) {
        return;
    }
    if (combo == NULL) {
        zero_bytes(&e->combos[index], sizeof(e->combos[index]));
        return;
    }
    e->combos[index] = *combo;
}

void g7_engine_set_macro(g7_engine_t *e, uint8_t index,
                         const g7_macro_step_t *steps, uint8_t count)
{
    if (index >= G7_ENGINE_MACROS) {
        return;
    }
    if (steps == NULL || count == 0) {
        e->macro_count[index] = 0;
        return;
    }
    if (count > G7_ENGINE_MACRO_STEPS) {
        count = G7_ENGINE_MACRO_STEPS;
    }
    for (unsigned i = 0; i < count; i++) {
        e->macros[index][i] = steps[i];
    }
    e->macro_count[index] = count;
}

void g7_engine_set_mouse_hook(g7_engine_t *e, uint8_t index,
                              const g7_mouse_velocity_t *hook)
{
    if (index >= G7_ENGINE_MOUSE_HOOKS) {
        return;
    }
    if (hook == NULL) {
        zero_bytes(&e->mouse_hooks[index], sizeof(e->mouse_hooks[index]));
        return;
    }
    e->mouse_hooks[index] = *hook;
}

void g7_engine_init(g7_engine_t *e, uint16_t tapping_term_ms)
{
    zero_bytes(e, sizeof(*e));
    e->tapping_term_ms = tapping_term_ms ? tapping_term_ms : G7_ENGINE_TAPPING_MS;
    e->combo_term_ms = 50u;
    e->default_layer = 0;
    e->layer_toggle_mask = 0;
    e->active_combo = -1;

    /* Layer 0 defaults to identity gamepad bindings. */
    for (unsigned i = 0; i < G7_BTN_COUNT; i++) {
        e->keys[0][i] = g7_key_basic(G7_TARGET_GAMEPAD, (uint16_t)i);
    }
}

void g7_engine_tick_ex(g7_engine_t *e, uint32_t now_ms, const g7_input_t *in,
                       int16_t gyro_x, int16_t gyro_y, g7_output_t *out)
{
    e->gyro_x = gyro_x;
    e->gyro_y = gyro_y;

    macro_tick(e, now_ms);
    resolve_expired_tapholds(e, now_ms);
    resolve_expired_combos(e, now_ms);

    uint32_t cur = (in != NULL) ? in->buttons : 0u;
    uint32_t prev = e->last_buttons_valid ? e->last_buttons : 0u;
    uint32_t valid_mask = (G7_BTN_COUNT >= 32u) ? 0xFFFFFFFFu
                                                : ((1u << G7_BTN_COUNT) - 1u);
    cur &= valid_mask;
    prev &= valid_mask;
    uint32_t diff = cur ^ prev;

    /* Releases before presses so simultaneous swaps resolve cleanly. */
    for (unsigned i = 0; i < G7_BTN_COUNT; i++) {
        if ((diff & G7_BIT(i)) != 0 && (cur & G7_BIT(i)) == 0) {
            process_release(e, now_ms, (uint8_t)i);
        }
    }
    for (unsigned i = 0; i < G7_BTN_COUNT; i++) {
        if ((diff & G7_BIT(i)) != 0 && (cur & G7_BIT(i)) != 0) {
            process_press(e, now_ms, (uint8_t)i);
        }
    }
    e->last_buttons = cur;
    e->last_buttons_valid = 1;

    compute_output(e, now_ms, in, out);
}

void g7_engine_tick(g7_engine_t *e, uint32_t now_ms, const g7_input_t *in,
                    g7_output_t *out)
{
    g7_engine_tick_ex(e, now_ms, in, 0, 0, out);
}
