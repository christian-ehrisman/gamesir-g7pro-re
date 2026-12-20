#include <stdio.h>
#include "g7_input.h"

static int failures;
static int checks;

#define CHECK(cond) do { \
    checks++; \
    if (!(cond)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

int main(void)
{
    g7_profile_t p;
    g7_input_t in = {0};
    g7_output_t out;

    g7_profile_default(&p);
    in.lx = 100; in.ly = -200; in.rx = 300; in.ry = -400;
    in.lt = 12; in.rt = 200;
    in.buttons = G7_BIT(G7_BTN_A) | G7_BIT(G7_BTN_LB) | G7_BIT(G7_BTN_RT);
    g7_map_input(&p, &in, &out);
    CHECK(out.gamepad_buttons == in.buttons);
    CHECK(out.lx == 100 && out.ly == -200 && out.rx == 300 && out.ry == -400);
    CHECK(out.lt == 12 && out.rt == 200);
    CHECK(out.kbd_key_count == 0 && out.mouse_buttons == 0);

    /* Remap physical A to logical B; B to keyboard F11; Share to mouse left. */
    p.bindings[G7_BTN_A].kind = G7_TARGET_GAMEPAD;
    p.bindings[G7_BTN_A].code = G7_BTN_B;
    p.bindings[G7_BTN_B].kind = G7_TARGET_KEYBOARD;
    p.bindings[G7_BTN_B].code = 0x44; /* F11 */
    p.bindings[G7_BTN_SHARE].kind = G7_TARGET_MOUSE;
    p.bindings[G7_BTN_SHARE].code = 0x01;
    p.bindings[G7_BTN_VIEW].kind = G7_TARGET_KEYBOARD;
    p.bindings[G7_BTN_VIEW].code = 0x07E1; /* left shift modifier */

    in.buttons = G7_BIT(G7_BTN_A) | G7_BIT(G7_BTN_B) | G7_BIT(G7_BTN_SHARE) | G7_BIT(G7_BTN_VIEW);
    g7_map_input(&p, &in, &out);
    CHECK((out.gamepad_buttons & G7_BIT(G7_BTN_B)) != 0);
    CHECK((out.gamepad_buttons & G7_BIT(G7_BTN_A)) == 0);
    CHECK(out.kbd_key_count == 1 && out.kbd_keys[0] == 0x44);
    CHECK(out.kbd_modifiers == 0x02);
    CHECK(out.mouse_buttons == 0x01);

    /* Simultaneous key rollover: 10 distinct keys, duplicates collapsed. */
    for (unsigned i = 0; i < G7_BTN_COUNT; i++) {
        p.bindings[i].kind = G7_TARGET_KEYBOARD;
        p.bindings[i].code = (uint16_t)(0x04 + (i <= 6 ? (i == 6 ? 0 : i) : i));
    }
    in.buttons = 0xFFFFFFFFu;
    g7_map_input(&p, &in, &out);
    CHECK(out.kbd_key_count == 10);
    CHECK(out.kbd_keys[0] == 0x04 && out.kbd_keys[1] == 0x05);
    CHECK(out.kbd_keys[9] == 0x0E); /* 4..9 then 11..14 -> last is 0x0E */

    printf("test_input: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
