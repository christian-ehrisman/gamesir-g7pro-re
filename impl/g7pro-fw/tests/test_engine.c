#include <stdio.h>
#include <string.h>
#include "g7_engine.h"

static int failures;
static int checks;

#define CHECK(cond) do { \
    checks++; \
    if (!(cond)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

static int has_key(const g7_output_t *o, uint8_t usage)
{
    for (unsigned i = 0; i < o->kbd_key_count; i++) {
        if (o->kbd_keys[i] == usage) {
            return 1;
        }
    }
    return 0;
}

static int has_consumer(const g7_output_t *o, uint16_t usage)
{
    for (unsigned i = 0; i < o->consumer_count; i++) {
        if (o->consumer[i] == usage) {
            return 1;
        }
    }
    return 0;
}

static void test_basic_and_axes(void)
{
    g7_engine_t e;
    g7_input_t in;
    g7_output_t out;

    memset(&in, 0, sizeof(in));
    g7_engine_init(&e, 200);
    in.lx = 100; in.ly = -200; in.rx = 300; in.ry = -400;
    in.lt = 12; in.rt = 200;
    in.buttons = G7_BIT(G7_BTN_A) | G7_BIT(G7_BTN_LB);

    g7_engine_tick(&e, 0, &in, &out);
    CHECK(out.gamepad_buttons == in.buttons);
    CHECK(out.lx == 100 && out.ly == -200 && out.rx == 300 && out.ry == -400);
    CHECK(out.lt == 12 && out.rt == 200);
    CHECK(out.kbd_key_count == 0);

    g7_engine_tick(&e, 10, &in, &out);
    CHECK(out.gamepad_buttons == in.buttons);

    in.buttons = 0;
    g7_engine_tick(&e, 20, &in, &out);
    CHECK(out.gamepad_buttons == 0);
}

static void test_mo_tg_layers(void)
{
    g7_engine_t e;
    g7_input_t in;
    g7_output_t out;

    memset(&in, 0, sizeof(in));
    g7_engine_init(&e, 200);
    g7_key_action_t kb_a = g7_key_basic(G7_TARGET_KEYBOARD, 0x04);
    g7_key_action_t cons_a = g7_key_basic(G7_TARGET_CONSUMER, 0x00CD);
    g7_engine_set_binding(&e, 1, G7_BTN_A, &kb_a);
    g7_engine_set_binding(&e, 2, G7_BTN_A, &cons_a);
    g7_key_action_t mo1 = g7_key_mo(1);
    g7_key_action_t tg2 = g7_key_tg(2);
    g7_engine_set_binding(&e, 0, G7_BTN_LB, &mo1);
    g7_engine_set_binding(&e, 0, G7_BTN_RB, &tg2);

    /* MO layer: active only while LB is held. */
    in.buttons = G7_BIT(G7_BTN_LB);
    g7_engine_tick(&e, 0, &in, &out);
    CHECK(g7_engine_layer_active(&e, 1));
    in.buttons = G7_BIT(G7_BTN_LB) | G7_BIT(G7_BTN_A);
    g7_engine_tick(&e, 10, &in, &out);
    CHECK(has_key(&out, 0x04));
    CHECK(out.gamepad_buttons == 0);
    in.buttons = G7_BIT(G7_BTN_LB);
    g7_engine_tick(&e, 20, &in, &out);
    CHECK(out.kbd_key_count == 0);
    in.buttons = 0;
    g7_engine_tick(&e, 30, &in, &out);
    CHECK(!g7_engine_layer_active(&e, 1));

    /* TG layer: toggled across presses. */
    in.buttons = G7_BIT(G7_BTN_RB);
    g7_engine_tick(&e, 40, &in, &out);
    CHECK(g7_engine_layer_active(&e, 2));
    in.buttons = 0;
    g7_engine_tick(&e, 50, &in, &out);
    CHECK(g7_engine_layer_active(&e, 2));
    in.buttons = G7_BIT(G7_BTN_A);
    g7_engine_tick(&e, 60, &in, &out);
    CHECK(has_consumer(&out, 0x00CD));
    in.buttons = 0;
    g7_engine_tick(&e, 70, &in, &out);
    in.buttons = G7_BIT(G7_BTN_RB);
    g7_engine_tick(&e, 80, &in, &out);
    CHECK(!g7_engine_layer_active(&e, 2));
    in.buttons = 0;
    g7_engine_tick(&e, 90, &in, &out);
    in.buttons = G7_BIT(G7_BTN_A);
    g7_engine_tick(&e, 100, &in, &out);
    CHECK((out.gamepad_buttons & G7_BIT(G7_BTN_A)) != 0);
}

static void test_tap_hold(void)
{
    g7_engine_t e;
    g7_input_t in;
    g7_output_t out;

    memset(&in, 0, sizeof(in));
    g7_engine_init(&e, 200);
    g7_key_action_t kb_a = g7_key_basic(G7_TARGET_KEYBOARD, 0x04);
    g7_key_action_t lt = g7_key_lt(1, G7_TARGET_GAMEPAD, G7_BTN_B);
    g7_key_action_t mt = g7_key_mt(G7_TARGET_KEYBOARD, 0x07E1, /* LShift */
                                   G7_TARGET_KEYBOARD, 0x04);   /* a */
    g7_engine_set_binding(&e, 1, G7_BTN_A, &kb_a);
    g7_engine_set_binding(&e, 0, G7_BTN_LB, &lt);
    g7_engine_set_binding(&e, 0, G7_BTN_RB, &mt);

    /* LT tap: release before tapping term fires the tap action once. */
    in.buttons = G7_BIT(G7_BTN_LB);
    g7_engine_tick(&e, 0, &in, &out);
    CHECK(out.gamepad_buttons == 0 && out.kbd_key_count == 0);
    in.buttons = 0;
    g7_engine_tick(&e, 50, &in, &out);
    CHECK((out.gamepad_buttons & G7_BIT(G7_BTN_B)) != 0);
    g7_engine_tick(&e, 60, &in, &out);
    CHECK(out.gamepad_buttons == 0);

    /* LT hold: layer after tapping term, and retro-hold on another key. */
    in.buttons = G7_BIT(G7_BTN_LB);
    g7_engine_tick(&e, 100, &in, &out);
    CHECK(!g7_engine_layer_active(&e, 1));
    g7_engine_tick(&e, 300, &in, &out);
    CHECK(g7_engine_layer_active(&e, 1));
    in.buttons = G7_BIT(G7_BTN_LB) | G7_BIT(G7_BTN_A);
    g7_engine_tick(&e, 310, &in, &out);
    CHECK(has_key(&out, 0x04));
    in.buttons = G7_BIT(G7_BTN_LB);
    g7_engine_tick(&e, 320, &in, &out);
    in.buttons = 0;
    g7_engine_tick(&e, 330, &in, &out);
    CHECK(!g7_engine_layer_active(&e, 1));

    /* Retro tapping: another key pressed before the term makes it a hold. */
    in.buttons = G7_BIT(G7_BTN_LB);
    g7_engine_tick(&e, 400, &in, &out);
    in.buttons = G7_BIT(G7_BTN_LB) | G7_BIT(G7_BTN_A);
    g7_engine_tick(&e, 450, &in, &out);
    CHECK(g7_engine_layer_active(&e, 1));
    CHECK(has_key(&out, 0x04));
    in.buttons = 0;
    g7_engine_tick(&e, 460, &in, &out);

    /* MT tap: 'a' without modifier. */
    in.buttons = G7_BIT(G7_BTN_RB);
    g7_engine_tick(&e, 500, &in, &out);
    CHECK(out.kbd_key_count == 0 && out.kbd_modifiers == 0);
    in.buttons = 0;
    g7_engine_tick(&e, 550, &in, &out);
    CHECK(has_key(&out, 0x04));
    CHECK(out.kbd_modifiers == 0);
    g7_engine_tick(&e, 560, &in, &out);
    CHECK(out.kbd_key_count == 0);

    /* MT hold: modifier after the term. */
    in.buttons = G7_BIT(G7_BTN_RB);
    g7_engine_tick(&e, 600, &in, &out);
    g7_engine_tick(&e, 800, &in, &out);
    CHECK(out.kbd_modifiers == 0x02);
    in.buttons = 0;
    g7_engine_tick(&e, 810, &in, &out);
    CHECK(out.kbd_modifiers == 0);

    /* MT retro-hold when another key is pressed before the term. */
    in.buttons = G7_BIT(G7_BTN_RB);
    g7_engine_tick(&e, 900, &in, &out);
    in.buttons = G7_BIT(G7_BTN_RB) | G7_BIT(G7_BTN_A);
    g7_engine_tick(&e, 920, &in, &out);
    CHECK(out.kbd_modifiers == 0x02);
    CHECK((out.gamepad_buttons & G7_BIT(G7_BTN_A)) != 0);
    in.buttons = 0;
    g7_engine_tick(&e, 930, &in, &out);
    CHECK(out.kbd_modifiers == 0);
}

static void test_combos(void)
{
    g7_engine_t e;
    g7_input_t in;
    g7_output_t out;

    memset(&in, 0, sizeof(in));
    g7_engine_init(&e, 200);
    g7_engine_combo_t combo = {
        .keys = G7_BIT(G7_BTN_A) | G7_BIT(G7_BTN_B),
        .action = { .kind = G7_TARGET_KEYBOARD, .code = 0x04 },
        .term_ms = 50,
    };
    g7_engine_set_combo(&e, 0, &combo);

    /* Completing the combo triggers its action and suppresses individual keys. */
    in.buttons = G7_BIT(G7_BTN_A);
    g7_engine_tick(&e, 0, &in, &out);
    CHECK(out.gamepad_buttons == 0 && out.kbd_key_count == 0);
    in.buttons = G7_BIT(G7_BTN_A) | G7_BIT(G7_BTN_B);
    g7_engine_tick(&e, 20, &in, &out);
    CHECK(has_key(&out, 0x04));
    CHECK(out.gamepad_buttons == 0);
    in.buttons = G7_BIT(G7_BTN_B);
    g7_engine_tick(&e, 40, &in, &out);
    CHECK(out.kbd_key_count == 0);
    CHECK(out.gamepad_buttons == 0);
    in.buttons = 0;
    g7_engine_tick(&e, 50, &in, &out);

    /* Timeout resolves the deferred key individually. */
    in.buttons = G7_BIT(G7_BTN_A);
    g7_engine_tick(&e, 100, &in, &out);
    CHECK(out.gamepad_buttons == 0);
    g7_engine_tick(&e, 150, &in, &out);
    CHECK((out.gamepad_buttons & G7_BIT(G7_BTN_A)) != 0);
    in.buttons = G7_BIT(G7_BTN_A) | G7_BIT(G7_BTN_B);
    g7_engine_tick(&e, 160, &in, &out);
    CHECK((out.gamepad_buttons & G7_BIT(G7_BTN_A)) != 0);
    CHECK((out.gamepad_buttons & G7_BIT(G7_BTN_B)) == 0); /* B still deferred */
    g7_engine_tick(&e, 210, &in, &out);
    CHECK((out.gamepad_buttons & G7_BIT(G7_BTN_B)) != 0);
    in.buttons = 0;
    g7_engine_tick(&e, 220, &in, &out);
    CHECK(out.gamepad_buttons == 0);

    /* Releasing a deferred key before completion emits its own tap once. */
    in.buttons = G7_BIT(G7_BTN_A);
    g7_engine_tick(&e, 300, &in, &out);
    in.buttons = 0;
    g7_engine_tick(&e, 320, &in, &out);
    CHECK((out.gamepad_buttons & G7_BIT(G7_BTN_A)) != 0);
    g7_engine_tick(&e, 330, &in, &out);
    CHECK(out.gamepad_buttons == 0);
}

static void test_macro(void)
{
    g7_engine_t e;
    g7_input_t in;
    g7_output_t out;

    memset(&in, 0, sizeof(in));
    g7_engine_init(&e, 200);
    g7_macro_step_t steps[] = {
        { .kind = G7_MACRO_TAP, .binding = { G7_TARGET_KEYBOARD, 0x04 }, .delay_ms = 10 },
        { .kind = G7_MACRO_DELAY, .delay_ms = 20 },
        { .kind = G7_MACRO_TAP, .binding = { G7_TARGET_KEYBOARD, 0x05 }, .delay_ms = 10 },
    };
    g7_engine_set_macro(&e, 0, steps, 3);
    g7_key_action_t m = g7_key_macro(0);
    g7_engine_set_binding(&e, 0, G7_BTN_X, &m);

    in.buttons = G7_BIT(G7_BTN_X);
    g7_engine_tick(&e, 0, &in, &out);
    CHECK(!has_key(&out, 0x04));
    in.buttons = 0;
    g7_engine_tick(&e, 10, &in, &out);
    CHECK(has_key(&out, 0x04));
    g7_engine_tick(&e, 20, &in, &out);
    CHECK(!has_key(&out, 0x04));
    g7_engine_tick(&e, 30, &in, &out);
    CHECK(!has_key(&out, 0x04) && !has_key(&out, 0x05));
    g7_engine_tick(&e, 50, &in, &out);
    CHECK(has_key(&out, 0x05));
    g7_engine_tick(&e, 60, &in, &out);
    CHECK(!has_key(&out, 0x05));
    g7_engine_tick(&e, 70, &in, &out);
    CHECK(!has_key(&out, 0x05));
    g7_engine_tick(&e, 80, &in, &out);
    CHECK(!g7_engine_macro_running(&e));
}

static void test_oneshot(void)
{
    g7_engine_t e;
    g7_input_t in;
    g7_output_t out;

    memset(&in, 0, sizeof(in));
    g7_engine_init(&e, 200);
    g7_key_action_t osm = g7_key_oneshot(0xE1); /* LShift */
    g7_key_action_t kb = g7_key_basic(G7_TARGET_KEYBOARD, 0x04);
    g7_engine_set_binding(&e, 0, G7_BTN_A, &osm);
    g7_engine_set_binding(&e, 0, G7_BTN_B, &kb);

    in.buttons = G7_BIT(G7_BTN_A);
    g7_engine_tick(&e, 0, &in, &out);
    CHECK(out.kbd_modifiers == 0x02);
    in.buttons = 0;
    g7_engine_tick(&e, 10, &in, &out);
    CHECK(out.kbd_modifiers == 0x02); /* armed */
    in.buttons = G7_BIT(G7_BTN_B);
    g7_engine_tick(&e, 20, &in, &out);
    CHECK(out.kbd_modifiers == 0x02);
    CHECK(has_key(&out, 0x04));
    in.buttons = 0;
    g7_engine_tick(&e, 30, &in, &out);
    CHECK(out.kbd_modifiers == 0);
    CHECK(!has_key(&out, 0x04));
}

static void test_mouse_hooks(void)
{
    g7_engine_t e;
    g7_input_t in;
    g7_output_t out;

    memset(&in, 0, sizeof(in));
    g7_engine_init(&e, 200);
    g7_mouse_velocity_t hook = {
        .enabled = 1,
        .source = G7_MOUSE_SRC_LEFT_STICK,
        .deadzone = 200,
        .speed_cps = 2048,
    };
    g7_engine_set_mouse_hook(&e, 0, &hook);

    /* Deadzone 200 leaves 824 of 2048 deflection: 824 * 2048 cps * 10 ms
     * / (2048 * 1000) = 8.24 counts per 10 ms tick. */
    in.lx = 1024;
    g7_engine_tick(&e, 0, &in, &out);
    CHECK(out.mouse_dx == 0);
    g7_engine_tick(&e, 10, &in, &out);
    CHECK(out.mouse_dx == 8);
    g7_engine_tick(&e, 20, &in, &out);
    CHECK(out.mouse_dx == 8);
    g7_engine_tick(&e, 30, &in, &out);
    CHECK(out.mouse_dx == 8);

    in.lx = 100; /* inside deadzone */
    g7_engine_tick(&e, 40, &in, &out);
    CHECK(out.mouse_dx == 0);

    in.lx = 0; in.ly = 1024; /* stick up -> negative dy */
    g7_engine_tick(&e, 50, &in, &out);
    CHECK(out.mouse_dy == -8);

    /* Gyro hook. */
    memset(&in, 0, sizeof(in));
    g7_mouse_velocity_t gyro = {
        .enabled = 1,
        .source = G7_MOUSE_SRC_GYRO,
        .deadzone = 0,
        .speed_cps = 1024,
    };
    g7_engine_set_mouse_hook(&e, 1, &gyro);
    g7_engine_tick_ex(&e, 60, &in, 2048, 0, &out);
    CHECK(out.mouse_dx == 10);
}

static void test_profile_load_and_wheel(void)
{
    g7_engine_t e;
    g7_input_t in;
    g7_output_t out;
    g7_profile_t p;

    memset(&in, 0, sizeof(in));
    g7_engine_init(&e, 200);
    g7_profile_default(&p);
    p.bindings[G7_BTN_LB].kind = G7_TARGET_LAYER;
    p.bindings[G7_BTN_LB].code = 1;
    p.bindings[G7_BTN_A].kind = G7_TARGET_MOUSE_WHEEL;
    p.bindings[G7_BTN_A].code = 1;
    g7_engine_load_profile(&e, 0, &p);
    g7_key_action_t kb_f11 = g7_key_basic(G7_TARGET_KEYBOARD, 0x44);
    g7_engine_set_binding(&e, 1, G7_BTN_B, &kb_f11);

    in.buttons = G7_BIT(G7_BTN_LB);
    g7_engine_tick(&e, 0, &in, &out);
    CHECK(g7_engine_layer_active(&e, 1));
    in.buttons = G7_BIT(G7_BTN_LB) | G7_BIT(G7_BTN_B);
    g7_engine_tick(&e, 10, &in, &out);
    CHECK(has_key(&out, 0x44));
    in.buttons = 0;
    g7_engine_tick(&e, 20, &in, &out);

    /* Wheel binding pulses once per press. */
    in.buttons = G7_BIT(G7_BTN_A);
    g7_engine_tick(&e, 30, &in, &out);
    CHECK(out.wheel == 1);
    g7_engine_tick(&e, 40, &in, &out);
    CHECK(out.wheel == 0);
    in.buttons = 0;
    g7_engine_tick(&e, 50, &in, &out);
    in.buttons = G7_BIT(G7_BTN_A);
    g7_engine_tick(&e, 60, &in, &out);
    CHECK(out.wheel == 1);
}

int main(void)
{
    test_basic_and_axes();
    test_mo_tg_layers();
    test_tap_hold();
    test_combos();
    test_macro();
    test_oneshot();
    test_mouse_hooks();
    test_profile_load_and_wheel();
    printf("test_engine: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
