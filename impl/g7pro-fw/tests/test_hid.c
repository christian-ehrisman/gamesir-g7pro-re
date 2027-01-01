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
    CHECK(sizeof(g7_hid_desc_unified) == 247);
    /* BT copy: empty Generic Desktop / GamePad collection, then the unified
     * bytes up to the consumer collection unchanged, then the consumer
     * collection with usages 0x6F..0xEA (same report: RID 2, two 16-bit
     * slots); <= 255 B for the SDK's one-byte SDP length. */
    CHECK(sizeof(g7_hid_desc_bt) == 253 && sizeof(g7_hid_desc_bt) <= 255);
    {
        static const uint8_t pre[7] = {0x05, 0x01, 0x09, 0x05, 0xA1, 0x01, 0xC0};
        static const uint8_t cons_uni[] = {0x19, 0x00, 0x2A, 0xFF, 0x03, 0x15, 0x00, 0x26,
                                           0xFF, 0x03, 0x75, 0x10, 0x95, 0x02, 0x81, 0x00};
        static const uint8_t cons_bt[] = {0x19, 0x6F, 0x29, 0xEA, 0x15, 0x6F, 0x26, 0xEA,
                                          0x00, 0x75, 0x10, 0x95, 0x02, 0x81, 0x00};
        const unsigned head = 221; /* mouse + gamepad + keyboard */
        CHECK(memcmp(g7_hid_desc_bt, pre, sizeof(pre)) == 0);
        CHECK(memcmp(g7_hid_desc_bt + G7_HID_DESC_BT_PREFIX_LEN, g7_hid_desc_unified, head) == 0);
        /* consumer header (usage page, collection, RID 2) identical */
        CHECK(memcmp(g7_hid_desc_bt + G7_HID_DESC_BT_PREFIX_LEN + head, g7_hid_desc_unified + head,
                     9) == 0);
        CHECK(memcmp(g7_hid_desc_unified + head + 9, cons_uni, sizeof(cons_uni)) == 0);
        CHECK(memcmp(g7_hid_desc_bt + G7_HID_DESC_BT_PREFIX_LEN + head + 9, cons_bt,
                     sizeof(cons_bt)) == 0);
        CHECK(G7_HID_DESC_BT_PREFIX_LEN + head + 9 + sizeof(cons_bt) + 1 == sizeof(g7_hid_desc_bt));
        CHECK(g7_hid_desc_bt[sizeof(g7_hid_desc_bt) - 1] == 0xC0);
    }
    /* Every descriptor must close all its collections (macOS refuses to
     * create the HID device otherwise; bisect #14). */
    {
        const uint8_t *ds[5] = {g7_hid_desc_gamepad, g7_hid_desc_composite, g7_hid_desc_unified,
                                g7_hid_desc_bt, g7_hid_desc_bt_xb};
        const unsigned ls[5] = {sizeof(g7_hid_desc_gamepad), sizeof(g7_hid_desc_composite),
                                sizeof(g7_hid_desc_unified), sizeof(g7_hid_desc_bt),
                                sizeof(g7_hid_desc_bt_xb)};
        for (int k = 0; k < 5; k++) {
            int depth = 0, neg = 0;
            unsigned i = 0;
            while (i < ls[k]) {
                uint8_t b = ds[k][i];
                unsigned sz = (b & 3) == 3 ? 4 : (b & 3);
                if ((b & 0xFC) == 0xA0) depth++;
                if ((b & 0xFC) == 0xC0) { depth--; if (depth < 0) neg = 1; }
                i += 1 + sz;
            }
            CHECK(i == ls[k] && depth == 0 && !neg);
        }
    }
    CHECK(g7_hid_desc_gamepad[0] == 0x05 && g7_hid_desc_gamepad[1] == 0x01);
    CHECK(g7_hid_desc_gamepad[2] == 0x09 && g7_hid_desc_gamepad[3] == 0x05);
    CHECK(g7_hid_desc_gamepad[77] == 0xC0);
    CHECK(g7_hid_desc_composite[0] == 0x05 && g7_hid_desc_composite[1] == 0x01);
    CHECK(g7_hid_desc_composite[6] == 0x85 && g7_hid_desc_composite[7] == G7_HID_RID_KEYBOARD);
    CHECK(g7_hid_desc_composite[213] == 0xC0);
    /* mouse first (macOS primary usage, notes/19), then gamepad, keyboard, consumer */
    CHECK(g7_hid_desc_unified[0] == 0x05 && g7_hid_desc_unified[1] == 0x01);
    CHECK(g7_hid_desc_unified[2] == 0x09 && g7_hid_desc_unified[3] == 0x02);
    CHECK(g7_hid_desc_unified[6] == 0x85 && g7_hid_desc_unified[7] == G7_HID_RID_MOUSE);
    CHECK(g7_hid_desc_unified[72] == 0xC0 && g7_hid_desc_unified[73] == 0xC0);
    CHECK(g7_hid_desc_unified[74] == 0x05 && g7_hid_desc_unified[76] == 0x09 &&
          g7_hid_desc_unified[77] == 0x05);
    CHECK(g7_hid_desc_unified[80] == 0x85 && g7_hid_desc_unified[81] == G7_HID_RID_GAMEPAD);
    CHECK(g7_hid_desc_unified[153] == 0xC0); /* gamepad collection closes */
    /* [74, 154): the receiver's XInput build leaves exactly these bytes out
     * (impl/g7pro-dongle/board/dg_usb.c DG_PAD_COL_AT / DG_PAD_COL_LEN). */
    CHECK(g7_hid_desc_unified[154] == 0x05 && g7_hid_desc_unified[157] == 0x06);
    CHECK(g7_hid_desc_unified[160] == 0x85 && g7_hid_desc_unified[161] == G7_HID_RID_KEYBOARD);
    CHECK(g7_hid_desc_unified[221] == 0x06 && g7_hid_desc_unified[222] == 0x0C);
    CHECK(g7_hid_desc_unified[246] == 0xC0);
    /* Global items in effect at the mouse X/Y input: Physical Min/Max must be
     * 0 (= use logical), else macOS scales relative motion to nothing (#H). */
    {
        const uint8_t *d = g7_hid_desc_unified;
        int32_t pmin = 0, pmax = 0, rid = 0, found = 0;
        unsigned nus = 0; uint32_t us[8];
        for (unsigned i = 0; i < sizeof(g7_hid_desc_unified);) {
            uint8_t p = d[i]; unsigned sz = p & 3u; if (sz == 3u) sz = 4u;
            uint8_t tag = p & 0xFCu; int32_t v = 0;
            for (unsigned k = 0; k < sz; k++) v |= (int32_t)d[i + 1 + k] << (8 * k);
            if (sz == 1 && (v & 0x80)) v -= 0x100;
            if (sz == 2 && (v & 0x8000)) v -= 0x10000;
            if (tag == 0x34) pmin = v; else if (tag == 0x44) pmax = v;
            else if (tag == 0x84) rid = v;
            else if (tag == 0x08 && nus < 8u) us[nus++] = (uint32_t)v;
            else if (tag == 0x80 || tag == 0xA0) {
                if (tag == 0x80 && rid == G7_HID_RID_MOUSE && nus == 2u && us[0] == 0x30u) {
                    found = 1;
                    CHECK(pmin == 0 && pmax == 0);
                }
                nus = 0;
            }
            i += 1u + sz;
        }
        CHECK(found);
    }
    CHECK(g7_hid_class_desc_gamepad[0] == 9 && g7_hid_class_desc_gamepad[1] == 0x21);
    CHECK(g7_hid_class_desc_gamepad[7] == 78 && g7_hid_class_desc_gamepad[8] == 0);
    CHECK(g7_hid_class_desc_composite[7] == 214 && g7_hid_class_desc_composite[8] == 0);
    CHECK(g7_hid_class_desc_unified[7] == 247 && g7_hid_class_desc_unified[8] == 0);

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

    /* Vizier layout (bt id vizier): the descriptor's RID 1 inputs add up to
     * the 10-byte payload, sticks are the first four GD axes, and the
     * encoder puts each button at its Vizier usage. */
    {
        const uint8_t *d = g7_hid_desc_bt_xb;
        uint32_t size = 0, count = 0, bits = 0, page = 0, axes[8];
        unsigned nax = 0, nus = 0; uint32_t us[8];
        for (unsigned i = 0; i < sizeof(g7_hid_desc_bt_xb);) {
            uint8_t p = d[i]; unsigned sz = p & 3u; if (sz == 3u) sz = 4u;
            uint8_t tag = p & 0xFCu; uint32_t v = 0;
            for (unsigned k = 0; k < sz; k++) v |= (uint32_t)d[i + 1 + k] << (8 * k);
            if (tag == 0x74) size = v; else if (tag == 0x94) count = v;
            else if (tag == 0x04) page = v;
            else if (tag == 0x08 && nus < 8u) us[nus++] = v;
            else if (tag == 0x80) {
                bits += size * count;
                for (unsigned k = 0; k < nus && page == 1u; k++)
                    if (us[k] >= 0x30u && us[k] <= 0x35u && nax < 8u) axes[nax++] = us[k];
                nus = 0;
            } else if (tag == 0xA0) nus = 0;
            i += 1u + sz;
        }
        CHECK(bits == 8u * G7_HID_GAMEPAD_PAYLOAD_LEN);
        CHECK(nax == 4 && axes[0] == 0x30 && axes[1] == 0x31 && axes[2] == 0x32 && axes[3] == 0x35);
    }
    memset(&out, 0, sizeof(out));
    g7_hid_gamepad_report_xb(&out, gp);
    CHECK(gp[0] == G7_HID_RID_GAMEPAD && gp[1] == 0 && gp[2] == 0 && gp[3] == 8);
    CHECK(gp[4] == 128 && gp[5] == 128 && gp[6] == 128 && gp[7] == 128);
    CHECK(gp[8] == 0 && gp[9] == 0 && gp[10] == 0);
    out.gamepad_buttons = G7_BIT(G7_BTN_R4) | G7_BIT(G7_BTN_R5) | G7_BIT(G7_BTN_L4) |
                          G7_BIT(G7_BTN_L5) | G7_BIT(G7_BTN_SHARE) | G7_BIT(G7_BTN_M) |
                          G7_BIT(G7_BTN_DPAD_UP);
    out.lx = 2047; out.ly = 2047; out.rx = -2048; out.lt = 10; out.rt = 200;
    g7_hid_gamepad_report_xb(&out, gp);
    CHECK(gp[1] == ((1u << 2) | (1u << 5)));             /* R4 = 3, R5 = 6 */
    CHECK(gp[2] == ((1u << 0) | (1u << 1) | (1u << 7))); /* L4 = 9, L5 = 10, M = 16 */
    CHECK(gp[3] == (0x10u | 0u));                         /* Share bit 4, hat up = 0 */
    CHECK(gp[4] == 255 && gp[5] == 1 && gp[6] == 1 && gp[7] == 128);
    CHECK(gp[8] == 10 && gp[9] == 200);
    out.gamepad_buttons = G7_BIT(G7_BTN_A) | G7_BIT(G7_BTN_X) | G7_BIT(G7_BTN_HOME) |
                          G7_BIT(G7_BTN_RS);
    g7_hid_gamepad_report_xb(&out, gp);
    CHECK(gp[1] == ((1u << 0) | (1u << 3)));             /* A = 1, X = 4 */
    CHECK(gp[2] == ((1u << 4) | (1u << 6)));             /* Home = 13, RS = 15 */
    memset(&out, 0, sizeof(out));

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
