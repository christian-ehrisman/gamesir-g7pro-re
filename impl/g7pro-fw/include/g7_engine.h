#ifndef G7_ENGINE_H
#define G7_ENGINE_H

#include <stdint.h>
#include "g7_input.h"

/* Stateful, time-stamped QMK-style input engine for the G7 Pro.
 *
 * The engine is host-testable and target-independent.  It consumes raw
 * button snapshots (or explicit press/release events) plus a millisecond
 * clock and produces the same g7_output_t that the HID report encoders use.
 *
 * Supported behaviour:
 *   - layers: MO (momentary), TG (toggle), LT (tap-hold layer)
 *   - tap-hold: MT (tap-hold binding), LT (tap layer), tapping term
 *   - multi-button combos with a deferral term
 *   - timed macros (down/up/tap/delay steps)
 *   - one-shot modifiers (armed until the next key press)
 *   - stick/gyro -> mouse velocity hooks with fractional accumulation
 *
 * Key actions can be loaded from an existing g7_profile_t (g7_input.h);
 * a G7_TARGET_LAYER binding becomes an MO layer action.
 */

#define G7_ENGINE_LAYERS       4u
#define G7_ENGINE_COMBOS       4u
#define G7_ENGINE_MACROS       4u
#define G7_ENGINE_MACRO_STEPS  16u
#define G7_ENGINE_MOUSE_HOOKS  2u
#define G7_ENGINE_TAPPING_MS   200u

typedef enum {
    G7_KEY_NONE = 0,
    G7_KEY_BASIC,       /* tap binding on press/release */
    G7_KEY_MO,          /* hold: activate layer */
    G7_KEY_TG,          /* toggle layer on press */
    G7_KEY_LT,          /* hold: layer, tap: tap binding */
    G7_KEY_MT,          /* hold: hold binding, tap: tap binding */
    G7_KEY_ONESHOT,     /* tap: arm one-shot modifier from tap binding */
    G7_KEY_MACRO        /* press: run macro index in `layer` */
} g7_key_kind_t;

typedef struct {
    uint8_t kind;       /* g7_key_kind_t */
    uint8_t layer;      /* MO/TG/LT layer, or MACRO index */
    g7_binding_t tap;   /* BASIC / LT / MT tap / ONESHOT modifier */
    g7_binding_t hold;  /* MT hold binding */
} g7_key_action_t;

g7_key_action_t g7_key_basic(uint8_t target, uint16_t code);
g7_key_action_t g7_key_mo(uint8_t layer);
g7_key_action_t g7_key_tg(uint8_t layer);
g7_key_action_t g7_key_lt(uint8_t layer, uint8_t tap_target, uint16_t tap_code);
g7_key_action_t g7_key_mt(uint8_t hold_target, uint16_t hold_code,
                          uint8_t tap_target, uint16_t tap_code);
/* usage is the keyboard modifier usage 0xE0..0xE7. */
g7_key_action_t g7_key_oneshot(uint8_t mod_usage);
g7_key_action_t g7_key_macro(uint8_t macro_index);

typedef enum {
    G7_MACRO_DOWN = 0,
    G7_MACRO_UP,
    G7_MACRO_TAP,
    G7_MACRO_DELAY
} g7_macro_step_kind_t;

typedef struct {
    uint8_t kind;       /* g7_macro_step_kind_t */
    g7_binding_t binding;
    uint16_t delay_ms;  /* TAP hold time / DELAY length (0 -> default) */
} g7_macro_step_t;

typedef struct {
    uint32_t keys;      /* bitmask of G7_BTN_* keys (at least two bits) */
    g7_binding_t action;
    uint16_t term_ms;   /* 0 -> engine default combo term */
} g7_engine_combo_t;

typedef enum {
    G7_MOUSE_SRC_LEFT_STICK = 0,
    G7_MOUSE_SRC_RIGHT_STICK,
    G7_MOUSE_SRC_GYRO
} g7_mouse_source_t;

typedef struct {
    uint8_t enabled;
    uint8_t source;      /* g7_mouse_source_t */
    uint16_t deadzone;   /* raw units ignored around center */
    uint16_t speed_cps;  /* counts per second at full deflection (2048) */
} g7_mouse_velocity_t;

typedef struct {
    uint8_t active;      /* physical key down */
    uint8_t phase;
    uint8_t auto_release;/* clear this key after one output tick */
    uint8_t latched_mods;/* one-shot modifiers latched onto this key */
    uint32_t press_ms;
    g7_key_action_t act;
} g7_engine_key_t;

enum {
    G7_PH_IDLE = 0,
    G7_PH_COMBO_PENDING,
    G7_PH_COMBO_CONSUMED,
    G7_PH_DEFER_TAP_HOLD,
    G7_PH_TAP_HELD,
    G7_PH_HOLD_ACTIVE
};

typedef struct {
    g7_key_action_t keys[G7_ENGINE_LAYERS][G7_BTN_COUNT];
    g7_engine_key_t state[G7_BTN_COUNT];

    uint8_t default_layer;
    uint8_t layer_toggle_mask;
    uint8_t oneshot_mods;     /* armed one-shot modifier bits */

    uint16_t tapping_term_ms;
    uint16_t combo_term_ms;
    uint8_t  last_buttons_valid;
    uint32_t last_buttons;

    g7_engine_combo_t combos[G7_ENGINE_COMBOS];
    int8_t active_combo;

    g7_macro_step_t macros[G7_ENGINE_MACROS][G7_ENGINE_MACRO_STEPS];
    uint8_t macro_count[G7_ENGINE_MACROS];
    uint8_t macro_active;
    uint8_t macro_idx;
    uint8_t macro_step;
    uint32_t macro_next_ms;
    uint8_t macro_release_pending;
    uint32_t macro_release_ms;
    uint8_t macro_binding_active;
    g7_binding_t macro_binding;

    g7_mouse_velocity_t mouse_hooks[G7_ENGINE_MOUSE_HOOKS];
    int32_t mouse_acc_x[G7_ENGINE_MOUSE_HOOKS];
    int32_t mouse_acc_y[G7_ENGINE_MOUSE_HOOKS];
    int32_t gyro_x;
    int32_t gyro_y;
    uint8_t time_valid;
    uint32_t last_ms;
    int8_t wheel_pulse;
} g7_engine_t;

void g7_engine_init(g7_engine_t *e, uint16_t tapping_term_ms);
void g7_engine_clear_layer(g7_engine_t *e, uint8_t layer);
void g7_engine_set_binding(g7_engine_t *e, uint8_t layer, uint8_t key,
                           const g7_key_action_t *act);
void g7_engine_load_profile(g7_engine_t *e, uint8_t layer,
                            const g7_profile_t *profile);
void g7_engine_set_default_layer(g7_engine_t *e, uint8_t layer);
void g7_engine_set_combo(g7_engine_t *e, uint8_t index,
                         const g7_engine_combo_t *combo);
void g7_engine_set_macro(g7_engine_t *e, uint8_t index,
                         const g7_macro_step_t *steps, uint8_t count);
void g7_engine_set_mouse_hook(g7_engine_t *e, uint8_t index,
                              const g7_mouse_velocity_t *hook);

/* Explicit press/release events (key = G7_BTN_* index). */
void g7_engine_key_event(g7_engine_t *e, uint32_t now_ms, uint8_t key, int pressed);

/* Advance timers/macros/mouse hooks, derive button edges from in->buttons,
 * and write the resulting output report fields. */
void g7_engine_tick(g7_engine_t *e, uint32_t now_ms, const g7_input_t *in,
                    g7_output_t *out);
/* Same, with a raw gyro rate (x/y) available to G7_MOUSE_SRC_GYRO hooks. */
void g7_engine_tick_ex(g7_engine_t *e, uint32_t now_ms, const g7_input_t *in,
                       int16_t gyro_x, int16_t gyro_y, g7_output_t *out);

/* True when the given layer is currently active. */
int g7_engine_layer_active(const g7_engine_t *e, uint8_t layer);
/* Macro state for diagnostics/tests. */
int g7_engine_macro_running(const g7_engine_t *e);

#endif /* G7_ENGINE_H */
