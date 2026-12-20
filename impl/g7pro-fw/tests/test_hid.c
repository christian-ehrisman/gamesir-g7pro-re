#include <stdio.h>
#include <string.h>
#include "g7_hid.h"

static int failures;
static int checks;

#define CHECK(cond) do { \
    checks++; \
    if (!(cond)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

int main(void)
{
    /* Descriptor sizes and headers. */
    CHECK(sizeof(g7_hid_desc_gamepad) == 78);
    CHECK(sizeof(g7_hid_desc_composite) == 214);
    CHECK(sizeof(g7_hid_desc_unified) == 246);
    CHECK(g7_hid_desc_gamepad[0] == 0x05 && g7_hid_desc_gamepad[1] == 0x01);
    CHECK(g7_hid_desc_gamepad[2] == 0x09 && g7_hid_desc_gamepad[3] == 0x05);
    CHECK(g7_hid_desc_gamepad[77] == 0xC0);
    CHECK(g7_hid_desc_composite[0] == 0x05 && g7_hid_desc_composite[1] == 0x01);
    CHECK(g7_hid_desc_composite[6] == 0x85 && g7_hid_desc_composite[7] == G7_HID_RID_KEYBOARD);
    CHECK(g7_hid_desc_composite[213] == 0xC0);
    CHECK(g7_hid_desc_unified[0] == 0x05 && g7_hid_desc_unified[1] == 0x01);
    CHECK(g7_hid_desc_unified[2] == 0x09 && g7_hid_desc_unified[3] == 0x05);
    CHECK(g7_hid_desc_unified[6] == 0x85 && g7_hid_desc_unified[7] == G7_HID_RID_GAMEPAD);
    CHECK(g7_hid_desc_unified[79] == 0xC0); /* gamepad collection closes at 80 */
    CHECK(g7_hid_desc_unified[80] == 0x05 && g7_hid_desc_unified[81] == 0x01);
    CHECK(g7_hid_desc_unified[86] == 0x85 && g7_hid_desc_unified[87] == G7_HID_RID_KEYBOARD);
    CHECK(g7_hid_desc_unified[245] == 0xC0);
    CHECK(g7_hid_class_desc_gamepad[0] == 9 && g7_hid_class_desc_gamepad[1] == 0x21);
    CHECK(g7_hid_class_desc_gamepad[7] == 78 && g7_hid_class_desc_gamepad[8] == 0);
    CHECK(g7_hid_class_desc_composite[7] == 214 && g7_hid_class_desc_composite[8] == 0);
    CHECK(g7_hid_class_desc_unified[7] == 246 && g7_hid_class_desc_unified[8] == 0);

    g7_output_t out;
    memset(&out, 0, sizeof(out));

    /* Neutral gamepad report (RID 1 + 10-byte payload). */
    uint8_t gp[G7_HID_GAMEPAD_RPT_LEN];
    CHECK(sizeof(gp) == 11);
    g7_hid_gamepad_report(&out, gp);
    CHECK(gp[0] == G7_HID_RID_GAMEPAD);
    CHECK(gp[1] == 0 && gp[2] == 0 && gp[3] == 0);
    CHECK(gp[4] == 8); /* neutral hat */
    CHECK(gp[5] == 128 && gp[6] == 128 && gp[9] == 128 && gp[10] == 128);
    CHECK(gp[7] == 0 && gp[8] == 0);

    /* Buttons map in HID usage order: A=1, B=2, ..., M=17. */
    out.gamepad_buttons = G7_BIT(G7_BTN_A) | G7_BIT(G7_BTN_B) |
                          G7_BIT(G7_BTN_VIEW) | G7_BIT(G7_BTN_M);
    g7_hid_gamepad_report(&out, gp);
    CHECK((gp[1] & 0x03) == 0x03);   /* A=1, B=2 */
    CHECK((gp[1] & 0x40) != 0);      /* View=7 -> bit6 */
    CHECK((gp[3] & 0x01) != 0);      /* M=17 -> payload byte2 bit0 */
    CHECK(gp[4] == 8);

    /* D-pad hat: up=0, up-right=1, right=2, down=4, left=6, up-left=7. */
    out.gamepad_buttons = G7_BIT(G7_BTN_DPAD_UP);
    g7_hid_gamepad_report(&out, gp);
    CHECK(gp[4] == 0);
    out.gamepad_buttons = G7_BIT(G7_BTN_DPAD_UP) | G7_BIT(G7_BTN_DPAD_RIGHT);
    g7_hid_gamepad_report(&out, gp);
    CHECK(gp[4] == 1);
    out.gamepad_buttons = G7_BIT(G7_BTN_DPAD_RIGHT);
    g7_hid_gamepad_report(&out, gp);
    CHECK(gp[4] == 2);
    out.gamepad_buttons = G7_BIT(G7_BTN_DPAD_DOWN);
    g7_hid_gamepad_report(&out, gp);
    CHECK(gp[4] == 4);
    out.gamepad_buttons = G7_BIT(G7_BTN_DPAD_LEFT);
    g7_hid_gamepad_report(&out, gp);
    CHECK(gp[4] == 6);
    out.gamepad_buttons = G7_BIT(G7_BTN_DPAD_UP) | G7_BIT(G7_BTN_DPAD_LEFT);
    g7_hid_gamepad_report(&out, gp);
    CHECK(gp[4] == 7);

    /* Axes: center 128, inversions and extremes. */
    out.gamepad_buttons = 0;
    out.lx = 127 * 16;      /* +2032 */
    out.ly = 127 * 16;
    out.rx = -127 * 16;
    out.ry = -127 * 16;
    out.lt = 0;
    out.rt = 255;
    g7_hid_gamepad_report(&out, gp);
    CHECK(gp[5] == 255);
    CHECK(gp[6] == 1);      /* Y inverted */
    CHECK(gp[7] == 0);      /* Z = LT */
    CHECK(gp[8] == 255);    /* Rz = RT */
    CHECK(gp[9] == 1);      /* Rx */
    CHECK(gp[10] == 255);   /* Ry inverted */
    out.lx = 0;
    out.lt = 200;
    g7_hid_gamepad_report(&out, gp);
    CHECK(gp[5] == 128 && gp[7] == 200);

    /* Keyboard composite report: RID3, modifier, reserved, key slots. */
    memset(&out, 0, sizeof(out));
    out.kbd_modifiers = 0x02;
    out.kbd_keys[0] = 0x04; /* a */
    out.kbd_keys[1] = 0x1A; /* w */
    out.kbd_key_count = 2;
    uint8_t kb[G7_HID_KEYBOARD_RPT_LEN];
    g7_hid_keyboard_report(&out, kb);
    CHECK(kb[0] == G7_HID_RID_KEYBOARD);
    CHECK(kb[1] == 0x02 && kb[2] == 0x00);
    CHECK(kb[3] == 0x04 && kb[4] == 0x1A && kb[5] == 0);
    CHECK(kb[12] == 0);

    /* Consumer report: RID2 + two little-endian usages. */
    memset(&out, 0, sizeof(out));
    out.consumer_count = 2;
    out.consumer[0] = 0x00CD; /* Play/Pause */
    out.consumer[1] = 0x00E9; /* Volume Increment */
    uint8_t cs[G7_HID_CONSUMER_RPT_LEN];
    g7_hid_consumer_report(&out, cs);
    CHECK(cs[0] == G7_HID_RID_CONSUMER);
    CHECK(cs[1] == 0xCD && cs[2] == 0x00);
    CHECK(cs[3] == 0xE9 && cs[4] == 0x00);
    out.consumer_count = 1;
    out.consumer[1] = 0x1234;
    g7_hid_consumer_report(&out, cs);
    CHECK(cs[1] == 0xCD && cs[3] == 0 && cs[4] == 0);

    /* Mouse report: RID9, buttons, LE dx/dy, wheel, pad. */
    memset(&out, 0, sizeof(out));
    out.mouse_buttons = 0x05;
    out.mouse_dx = -2;
    out.mouse_dy = 300;
    out.wheel = -1;
    uint8_t ms[G7_HID_MOUSE_RPT_LEN];
    g7_hid_mouse_report(&out, ms);
    CHECK(ms[0] == G7_HID_RID_MOUSE);
    CHECK(ms[1] == 0x05);
    CHECK(ms[2] == 0xFE && ms[3] == 0xFF);
    CHECK(ms[4] == 0x2C && ms[5] == 0x01);
    CHECK(ms[6] == 0xFF && ms[7] == 0);

    /* End-to-end: remap B -> consumer, A -> keyboard, Share -> mouse. */
    g7_profile_t p;
    g7_input_t in = {0};
    g7_profile_default(&p);
    p.bindings[G7_BTN_B].kind = G7_TARGET_CONSUMER;
    p.bindings[G7_BTN_B].code = 0x00CD;
    p.bindings[G7_BTN_A].kind = G7_TARGET_KEYBOARD;
    p.bindings[G7_BTN_A].code = 0x04;
    p.bindings[G7_BTN_SHARE].kind = G7_TARGET_MOUSE;
    p.bindings[G7_BTN_SHARE].code = 0x01;
    in.buttons = G7_BIT(G7_BTN_B) | G7_BIT(G7_BTN_A) | G7_BIT(G7_BTN_SHARE);
    in.lx = 0;
    g7_map_input(&p, &in, &out);
    CHECK(out.consumer_count == 1 && out.consumer[0] == 0x00CD);
    CHECK(out.kbd_key_count == 1 && out.kbd_keys[0] == 0x04);
    CHECK(out.mouse_buttons == 0x01);
    g7_hid_consumer_report(&out, cs);
    g7_hid_keyboard_report(&out, kb);
    g7_hid_mouse_report(&out, ms);
    CHECK(cs[1] == 0xCD && cs[2] == 0);
    CHECK(kb[3] == 0x04);
    CHECK(ms[1] == 0x01);

    /* Consumer rollover capped at two distinct usages. */
    g7_profile_clear(&p);
    p.bindings[G7_BTN_A].kind = G7_TARGET_CONSUMER;
    p.bindings[G7_BTN_A].code = 0x00E9;
    p.bindings[G7_BTN_B].kind = G7_TARGET_CONSUMER;
    p.bindings[G7_BTN_B].code = 0x00EA;
    p.bindings[G7_BTN_X].kind = G7_TARGET_CONSUMER;
    p.bindings[G7_BTN_X].code = 0x00CD;
    in.buttons = G7_BIT(G7_BTN_A) | G7_BIT(G7_BTN_B) | G7_BIT(G7_BTN_X);
    g7_map_input(&p, &in, &out);
    CHECK(out.consumer_count == 2);
    CHECK(out.consumer[0] == 0x00E9 && out.consumer[1] == 0x00EA);

    printf("test_hid: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
