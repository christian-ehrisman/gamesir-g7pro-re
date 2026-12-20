#include <stdio.h>
#include "g7_action.h"

static int failures;
static int checks;

#define CHECK(cond) do { \
    checks++; \
    if (!(cond)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

static void check_kbd(uint8_t action, uint16_t usage)
{
    g7_action_t a;
    CHECK(g7_action_decode(action, &a));
    CHECK(a.kind == G7_ACT_KBD_KEY && a.code == usage);
}

static void check_mod(uint8_t action, uint8_t bit)
{
    g7_action_t a;
    CHECK(g7_action_decode(action, &a));
    CHECK(a.kind == G7_ACT_KBD_MOD && a.code == bit);
    g7_binding_t b;
    CHECK(g7_action_to_binding(action, &b));
    CHECK(b.kind == G7_TARGET_KEYBOARD && b.code == (uint16_t)(0x07E0u + bit));
}

static void check_consumer(uint8_t action, uint16_t usage)
{
    g7_action_t a;
    CHECK(g7_action_decode(action, &a));
    CHECK(a.kind == G7_ACT_CONSUMER && a.code == usage);
}

int main(void)
{
    g7_action_t a;
    g7_binding_t b;

    /* Logical outputs 1..32. */
    for (uint8_t id = 1; id <= 32; id++) {
        CHECK(g7_action_decode(id, &a));
        CHECK(a.kind == G7_ACT_LOGICAL && a.code == id);
        CHECK(g7_action_to_binding(id, &b));
        CHECK(b.kind == G7_TARGET_GAMEPAD && b.code == (uint16_t)(id - 1u));
    }
    CHECK(!g7_action_decode(33, &a));
    CHECK(!g7_action_decode(49, &a));

    /* Keyboard usages 50..148. */
    check_kbd(50, 41);          /* Esc */
    check_kbd(51, 58);          /* F1 */
    check_kbd(62, 69);          /* F12 */
    check_kbd(63, 53);          /* PrintScreen */
    check_kbd(64, 30);          /* 1 */
    check_kbd(73, 39);          /* 0 */
    check_kbd(74, 45);
    check_kbd(78, 20);          /* CapsLock */
    check_kbd(79, 26);          /* W */
    check_kbd(86, 18);          /* O */
    check_kbd(90, 49);          /* \ */
    check_kbd(91, 57);
    check_kbd(92, 4);           /* A */
    check_kbd(99, 14);          /* K */
    check_kbd(103, 40);         /* Enter */
    check_kbd(105, 29);         /* Z */
    check_kbd(111, 16);         /* M */
    check_kbd(114, 56);         /* / */
    check_kbd(119, 44);         /* Space */
    check_kbd(122, 73);         /* Insert */
    check_kbd(123, 74);         /* Home */
    check_kbd(127, 78);         /* PgDn */
    check_kbd(128, 82);         /* Up */
    check_kbd(129, 81);         /* Down */
    check_kbd(130, 80);         /* Left */
    check_kbd(131, 79);         /* Right */
    check_kbd(132, 83);         /* NumLock */
    check_kbd(133, 84);
    check_kbd(136, 87);
    check_kbd(137, 99);         /* keypad . */
    check_kbd(138, 88);         /* keypad Enter */
    check_kbd(139, 98);         /* keypad 0 */
    check_kbd(140, 89);         /* keypad 1 */
    check_kbd(148, 97);         /* keypad 9 */

    /* Modifier actions. */
    check_mod(104, 1);
    check_mod(115, 5);
    check_mod(116, 0);
    check_mod(117, 3);
    check_mod(118, 2);
    check_mod(120, 6);
    check_mod(121, 4);

    /* Consumer usages 149..155. */
    check_consumer(149, 205);   /* Play/Pause */
    check_consumer(150, 183);   /* Stop */
    check_consumer(151, 181);   /* Next */
    check_consumer(152, 182);   /* Prev */
    check_consumer(153, 233);   /* Vol+ */
    check_consumer(154, 234);   /* Vol- */
    check_consumer(155, 226);   /* Mute */

    /* Mouse buttons 200..204: masks 1,4,2,8,16. */
    static const uint8_t mm[5] = {1, 4, 2, 8, 16};
    for (uint8_t k = 0; k < 5; k++) {
        CHECK(g7_action_decode((uint8_t)(200 + k), &a));
        CHECK(a.kind == G7_ACT_MOUSE_BTN && a.code == mm[k]);
        CHECK(g7_action_to_binding((uint8_t)(200 + k), &b));
        CHECK(b.kind == G7_TARGET_MOUSE && b.code == mm[k]);
    }
    CHECK(!g7_action_decode(156, &a));
    CHECK(!g7_action_decode(199, &a));

    /* Wheel up/down and misc. */
    CHECK(g7_action_decode(205, &a));
    CHECK(a.kind == G7_ACT_MOUSE_WHEEL && a.code == 1);
    CHECK(g7_action_to_binding(205, &b));
    CHECK(b.kind == G7_TARGET_MOUSE_WHEEL && b.code == 1);
    CHECK(g7_action_decode(206, &a));
    CHECK(a.kind == G7_ACT_MOUSE_WHEEL && a.code == 0xFFFF);
    CHECK(g7_action_decode(207, &a) == 0);
    CHECK(g7_action_decode(229, &a) == 0);
    CHECK(g7_action_decode(230, &a));
    CHECK(a.kind == G7_ACT_MISC && a.code == 0);
    CHECK(g7_action_to_binding(230, &b) == 0);
    CHECK(b.kind == G7_TARGET_NONE);
    CHECK(g7_action_decode(231, &a));
    CHECK(a.kind == G7_ACT_MISC && a.code == 1);
    CHECK(g7_action_decode(232, &a) == 0);
    CHECK(g7_action_decode(0, &a) == 0);

    /* End-to-end: apply decoded actions through a profile. */
    g7_profile_t p;
    g7_input_t in = {0};
    g7_output_t out;
    g7_profile_clear(&p);
    p.bindings[G7_BTN_A].kind = G7_TARGET_KEYBOARD;
    g7_action_to_binding(50, &p.bindings[G7_BTN_A]);      /* Esc */
    p.bindings[G7_BTN_B].kind = G7_TARGET_KEYBOARD;
    g7_action_to_binding(115, &p.bindings[G7_BTN_B]);     /* RShift */
    p.bindings[G7_BTN_X].kind = G7_TARGET_CONSUMER;
    g7_action_to_binding(153, &p.bindings[G7_BTN_X]);     /* Vol+ */
    p.bindings[G7_BTN_Y].kind = G7_TARGET_MOUSE;
    g7_action_to_binding(200, &p.bindings[G7_BTN_Y]);     /* mouse left */
    p.bindings[G7_BTN_SHARE].kind = G7_TARGET_MOUSE_WHEEL;
    g7_action_to_binding(205, &p.bindings[G7_BTN_SHARE]); /* wheel up */
    p.bindings[G7_BTN_VIEW].kind = G7_TARGET_MOUSE_WHEEL;
    g7_action_to_binding(206, &p.bindings[G7_BTN_VIEW]);  /* wheel down */
    p.bindings[G7_BTN_LB].kind = G7_TARGET_GAMEPAD;
    g7_action_to_binding(10, &p.bindings[G7_BTN_LB]);     /* logical ID10 */
    in.buttons = G7_BIT(G7_BTN_A) | G7_BIT(G7_BTN_B) | G7_BIT(G7_BTN_X) |
                 G7_BIT(G7_BTN_Y) | G7_BIT(G7_BTN_SHARE) | G7_BIT(G7_BTN_LB);
    g7_map_input(&p, &in, &out);
    CHECK(out.kbd_key_count == 1 && out.kbd_keys[0] == 41);
    CHECK(out.kbd_modifiers == 0x20);
    CHECK(out.consumer_count == 1 && out.consumer[0] == 233);
    CHECK(out.mouse_buttons == 1);
    CHECK(out.wheel == 1);
    CHECK(out.gamepad_buttons == G7_BIT(9)); /* ID10 -> bit 9 */
    /* Add wheel-down binding held too: net zero. */
    p.bindings[G7_BTN_RB] = p.bindings[G7_BTN_VIEW];
    in.buttons |= G7_BIT(G7_BTN_RB);
    g7_map_input(&p, &in, &out);
    CHECK(out.wheel == 0);

    /* 10-key rollover across the expanded keyboard queue. */
    g7_profile_clear(&p);
    for (unsigned i = 0; i < 12; i++) {
        p.bindings[i].kind = G7_TARGET_KEYBOARD;
        p.bindings[i].code = (uint16_t)(4 + i);
    }
    in.buttons = 0xFFFFFFFFu;
    g7_map_input(&p, &in, &out);
    CHECK(out.kbd_key_count == 10);
    CHECK(out.kbd_keys[0] == 4 && out.kbd_keys[9] == 13);

    /* Stock profile layout, cross-checked against OpenSir's host capture. */
    CHECK(G7_PROFILE_SIZE == 0x1E0u);
    CHECK(G7_PROFILE_BUTTON_BASE == 0x40u);
    CHECK(G7_PROFILE_BUTTON_STRIDE == 7u);
    CHECK(G7_PROFILE_TRIG_BASE == 0xCCu);
    CHECK(G7_PROFILE_STICK_L_BASE == 0x13Cu);
    CHECK(G7_PROFILE_STICK_R_BASE == 0x15Cu);
    CHECK(G7_PROFILE_ACTION_L_BASE == 0x19Cu);
    CHECK(G7_PROFILE_ACTION_R_BASE == 0x1BEu);

    for (unsigned k = 0; k < 16; k++) {
        CHECK(g7_profile_button_for_slot(k) == (uint8_t)(k + 1));
        CHECK(g7_profile_slot_for_button((uint8_t)(k + 1)) == (int)k);
    }
    CHECK(g7_profile_button_for_slot(16) == 17);
    CHECK(g7_profile_button_for_slot(17) == 31);
    CHECK(g7_profile_button_for_slot(18) == 18);
    CHECK(g7_profile_button_for_slot(19) == 32);
    CHECK(g7_profile_button_for_slot(20) == 0);
    CHECK(g7_profile_slot_for_button(17) == 16);
    CHECK(g7_profile_slot_for_button(31) == 17);
    CHECK(g7_profile_slot_for_button(18) == 18);
    CHECK(g7_profile_slot_for_button(32) == 19);
    CHECK(g7_profile_slot_for_button(0) == -1);
    CHECK(g7_profile_slot_for_button(33) == -1);
    CHECK(g7_profile_button_offset(9) == 0x78);
    CHECK(g7_profile_button_offset(17) == 0xB0);
    CHECK(g7_profile_button_offset(31) == 0xB7);
    CHECK(g7_profile_button_offset(18) == 0xBE);
    CHECK(g7_profile_button_offset(32) == 0xC5);
    CHECK(g7_profile_button_offset(33) == G7_PROFILE_INVALID_OFFSET);

    uint8_t prof[G7_PROFILE_SIZE];
    CHECK(g7_profile_init_defaults(prof) == 0);
    CHECK(prof[0x20] == 75 && prof[0x21] == 75 &&
          prof[0x22] == 75 && prof[0x23] == 75);
    CHECK(prof[0x24] == 0 && prof[0x25] == 0 && prof[0x26] == 1);
    CHECK(prof[0x27] == 50 && prof[0x28] == 50 && prof[0x2a] == 2);
    CHECK(prof[0x30] == G7_PROFILE_RATE_500);
    for (unsigned k = 0; k < 16; k++) {
        uint8_t *slot = &prof[0x40 + 7 * k];
        CHECK(slot[G7_PROFILE_DESC_VALUE] == 10);
        CHECK(slot[G7_PROFILE_DESC_REMAP] == 0);
    }
    for (unsigned k = 16; k < 20; k++) {
        uint8_t *slot = &prof[0x40 + 7 * k];
        CHECK(slot[G7_PROFILE_DESC_VALUE] == 10);
        CHECK(slot[G7_PROFILE_DESC_REMAP] == 1);
        CHECK(slot[G7_PROFILE_DESC_ACTION0] == g7_profile_button_for_slot(k));
    }
    CHECK(prof[0xcc + 1] == 10 && prof[0xcc + 3] == 5 && prof[0xcc + 6] == 100);
    CHECK(prof[0xe8 + 1] == 10 && prof[0xe8 + 14] == 90);
    CHECK(prof[0x13c + 0] == 1 && prof[0x13c + 3] == 10 && prof[0x13c + 4] == 100);
    CHECK(prof[0x15c + 0] == 1 && prof[0x15c + 3] == 10 && prof[0x15c + 6] == 100);
    CHECK(prof[0x19c + 0] == 0 && prof[0x19c + 7] == 1 && prof[0x19c + 9] == 100);
    CHECK(prof[0x1be + 0] == 0 && prof[0x1be + 3] == 1 && prof[0x1be + 5] == 100);

    /* OpenSir's captured A->B write is offset 0x7a, bytes {1, 10}. */
    CHECK(g7_profile_set_remap(prof, 9, 10) == 0);
    CHECK(prof[0x7a] == 1 && prof[0x7b] == 10 &&
          prof[0x7c] == 0 && prof[0x7d] == 0);
    CHECK(g7_profile_reset_remap(prof, 9) == 0);
    CHECK(prof[0x7a] == 0 && prof[0x7b] == 0);
    CHECK(g7_profile_set_remap(prof, 9, 33) == -1);
    CHECK(g7_profile_set_remap(prof, 0, 9) == -1);
    CHECK(g7_profile_set_remap(prof, 33, 9) == -1);
    CHECK(g7_profile_set_remap(prof, 18, 50) == 0);
    CHECK(prof[0xbe + 2] == 1 && prof[0xbe + 3] == 50);

    CHECK(g7_profile_set_vibration(prof, 0, 0) == 0 && prof[0x20] == 0);
    CHECK(g7_profile_set_vibration(prof, 2, 4) == 0 && prof[0x22] == 100);
    CHECK(g7_profile_set_vibration(prof, 4, 1) == -1);
    CHECK(g7_profile_set_vibration(prof, 0, 5) == -1);
    CHECK(g7_profile_set_report_rate(prof, 1000) == 0 && prof[0x30] == 2);
    CHECK(g7_profile_set_report_rate(prof, 250) == 0 && prof[0x30] == 0);
    CHECK(g7_profile_set_report_rate(prof, 333) == -1);
    CHECK(g7_profile_set_stick_deadzone(prof, 0, 3) == 0 && prof[0x13f] == 3);
    CHECK(g7_profile_set_stick_deadzone(prof, 1, 25) == 0 && prof[0x15f] == 25);
    CHECK(g7_profile_set_stick_deadzone(prof, 2, 3) == -1);
    CHECK(g7_profile_set_stick_deadzone(prof, 0, 101) == -1);
    CHECK(g7_profile_init_defaults(0) == -1);
    CHECK(g7_profile_set_remap(0, 9, 9) == -1);

    printf("test_action: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
