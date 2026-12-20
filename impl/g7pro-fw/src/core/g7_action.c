#include "g7_action.h"

static int decode_keyboard(uint8_t a, uint16_t *usage, uint8_t *mod_bit)
{
    /* Modifier actions (OR into modifier byte, stock 0x1e1a6ae table). */
    switch (a) {
    case 104: *mod_bit = 1; return 1; /* Left Shift */
    case 115: *mod_bit = 5; return 1; /* Right Shift */
    case 116: *mod_bit = 0; return 1; /* Left Ctrl */
    case 117: *mod_bit = 3; return 1; /* Left GUI */
    case 118: *mod_bit = 2; return 1; /* Left Alt */
    case 120: *mod_bit = 6; return 1; /* Right Alt */
    case 121: *mod_bit = 4; return 1; /* Right Ctrl */
    default: break;
    }

    if (a >= 51 && a <= 62) {          /* F1..F12 -> 0x3A..0x45 */
        *usage = (uint16_t)(58u + (a - 51u));
        return 1;
    }
    if (a >= 64 && a <= 73) {          /* 1..0 -> 0x1E..0x27 */
        *usage = (uint16_t)(30u + (a - 64u));
        return 1;
    }
    if (a >= 123 && a <= 127) {        /* Insert/Home/PgUp/Del/End/PgDn */
        *usage = (uint16_t)(74u + (a - 123u));
        return 1;
    }
    if (a >= 133 && a <= 136) {        /* keypad / * - + -> 84..87 */
        *usage = (uint16_t)(84u + (a - 133u));
        return 1;
    }
    if (a >= 140 && a <= 148) {        /* keypad 1..9 -> 89..97 */
        *usage = (uint16_t)(89u + (a - 140u));
        return 1;
    }

    switch (a) {
    case 50:  *usage = 41; return 1;   /* Esc */
    case 63:  *usage = 53; return 1;   /* PrintScreen */
    case 74:  *usage = 45; return 1;   /* - _ */
    case 75:  *usage = 46; return 1;   /* = + */
    case 76:  *usage = 42; return 1;   /* Backspace */
    case 77:  *usage = 43; return 1;   /* Tab */
    case 78:  *usage = 20; return 1;   /* CapsLock */
    case 79:  *usage = 26; return 1;   /* W */
    case 80:  *usage = 8;  return 1;   /* E */
    case 81:  *usage = 21; return 1;   /* R */
    case 82:  *usage = 23; return 1;   /* T */
    case 83:  *usage = 28; return 1;   /* Y */
    case 84:  *usage = 24; return 1;   /* U */
    case 85:  *usage = 12; return 1;   /* I */
    case 86:  *usage = 18; return 1;   /* O */
    case 87:  *usage = 19; return 1;   /* P */
    case 88:  *usage = 47; return 1;   /* ] } */
    case 89:  *usage = 48; return 1;   /* } */
    case 90:  *usage = 49; return 1;   /* \ | */
    case 91:  *usage = 57; return 1;   /* CapsLock (stock 57) */
    case 92:  *usage = 4;  return 1;   /* A */
    case 93:  *usage = 22; return 1;   /* S */
    case 94:  *usage = 7;  return 1;   /* D */
    case 95:  *usage = 9;  return 1;   /* F */
    case 96:  *usage = 10; return 1;   /* G */
    case 97:  *usage = 11; return 1;   /* H */
    case 98:  *usage = 13; return 1;   /* J */
    case 99:  *usage = 14; return 1;   /* K */
    case 100: *usage = 15; return 1;   /* L */
    case 101: *usage = 51; return 1;   /* ; : */
    case 102: *usage = 52; return 1;   /* ' " */
    case 103: *usage = 40; return 1;   /* Enter */
    case 105: *usage = 29; return 1;   /* Z */
    case 106: *usage = 27; return 1;   /* X */
    case 107: *usage = 6;  return 1;   /* C */
    case 108: *usage = 25; return 1;   /* V */
    case 109: *usage = 5;  return 1;   /* B */
    case 110: *usage = 17; return 1;   /* N */
    case 111: *usage = 16; return 1;   /* M */
    case 112: *usage = 54; return 1;   /* , < */
    case 113: *usage = 55; return 1;   /* . > */
    case 114: *usage = 56; return 1;   /* / ? */
    case 119: *usage = 44; return 1;   /* Space */
    case 122: *usage = 73; return 1;   /* Insert */
    case 128: *usage = 82; return 1;   /* Up */
    case 129: *usage = 81; return 1;   /* Down */
    case 130: *usage = 80; return 1;   /* Left */
    case 131: *usage = 79; return 1;   /* Right */
    case 132: *usage = 83; return 1;   /* NumLock */
    case 137: *usage = 99; return 1;   /* keypad . */
    case 138: *usage = 88; return 1;   /* keypad Enter */
    case 139: *usage = 98; return 1;   /* keypad 0 */
    default: return 0;
    }
}

int g7_action_decode(uint8_t action, g7_action_t *out)
{
    if (out == 0) {
        return 0;
    }
    out->kind = G7_ACT_NONE;
    out->code = 0;

    if (action >= 1 && action <= 32) {
        out->kind = G7_ACT_LOGICAL;
        out->code = action;
        return 1;
    }
    if (action >= 50 && action <= 148) {
        uint16_t usage = 0;
        uint8_t mod_bit = 0;
        if (decode_keyboard(action, &usage, &mod_bit)) {
            if (mod_bit != 0 || action == 116) {
                out->kind = G7_ACT_KBD_MOD;
                out->code = mod_bit;
            } else {
                out->kind = G7_ACT_KBD_KEY;
                out->code = usage;
            }
            return 1;
        }
        return 0;
    }
    if (action >= 149 && action <= 155) {
        static const uint16_t consumer[7] = {
            205, 183, 181, 182, 233, 234, 226
        };
        out->kind = G7_ACT_CONSUMER;
        out->code = consumer[action - 149];
        return 1;
    }
    if (action >= 200 && action <= 204) {
        static const uint8_t mask[5] = {1, 4, 2, 8, 16};
        out->kind = G7_ACT_MOUSE_BTN;
        out->code = mask[action - 200];
        return 1;
    }
    if (action == 205 || action == 206) {
        out->kind = G7_ACT_MOUSE_WHEEL;
        out->code = (action == 205) ? 1u : 0xFFFFu;
        return 1;
    }
    if (action == 230 || action == 231) {
        out->kind = G7_ACT_MISC;
        out->code = (uint16_t)(action - 230u);
        return 1;
    }
    return 0;
}

int g7_action_to_binding(uint8_t action, g7_binding_t *out)
{
    if (out == 0) {
        return 0;
    }
    g7_action_t act;
    if (!g7_action_decode(action, &act)) {
        return 0;
    }
    out->kind = G7_TARGET_NONE;
    out->code = 0;
    switch ((g7_action_kind_t)act.kind) {
    case G7_ACT_LOGICAL:
        out->kind = G7_TARGET_GAMEPAD;
        out->code = (uint16_t)(act.code - 1u); /* stock ID 1..32 -> bit 0..31 */
        return 1;
    case G7_ACT_KBD_KEY:
        out->kind = G7_TARGET_KEYBOARD;
        out->code = act.code;
        return 1;
    case G7_ACT_KBD_MOD:
        out->kind = G7_TARGET_KEYBOARD;
        out->code = (uint16_t)(0x07E0u + act.code);
        return 1;
    case G7_ACT_CONSUMER:
        out->kind = G7_TARGET_CONSUMER;
        out->code = act.code;
        return 1;
    case G7_ACT_MOUSE_BTN:
        out->kind = G7_TARGET_MOUSE;
        out->code = act.code;
        return 1;
    case G7_ACT_MOUSE_WHEEL:
        out->kind = G7_TARGET_MOUSE_WHEEL;
        out->code = act.code;
        return 1;
    default:
        return 0; /* misc actions have no HID binding */
    }
}

/* ---------------------------------------------------------------------------
 * Stock profile struct layout helpers.
 * ------------------------------------------------------------------------- */

static const uint8_t k_slot_ids[G7_PROFILE_BUTTON_SLOTS] = {
    1, 2, 3, 4, 5, 6, 7, 8, 9, 10,
    11, 12, 13, 14, 15, 16, 17, 31, 18, 32
};

uint8_t g7_profile_button_for_slot(unsigned slot)
{
    if (slot >= G7_PROFILE_BUTTON_SLOTS) {
        return 0;
    }
    return k_slot_ids[slot];
}

int g7_profile_slot_for_button(uint8_t button_id)
{
    if (button_id >= 1 && button_id <= 16) {
        return (int)(button_id - 1u);
    }
    switch (button_id) {
    case 17: return 16;
    case 31: return 17;
    case 18: return 18;
    case 32: return 19;
    default: return -1;
    }
}

uint32_t g7_profile_button_offset(uint8_t button_id)
{
    int slot = g7_profile_slot_for_button(button_id);
    if (slot < 0) {
        return G7_PROFILE_INVALID_OFFSET;
    }
    return G7_PROFILE_BUTTON_BASE +
           G7_PROFILE_BUTTON_STRIDE * (uint32_t)slot;
}

int g7_profile_init_defaults(uint8_t *out)
{
    if (out == 0) {
        return -1;
    }
    for (unsigned i = 0; i < G7_PROFILE_SIZE; i++) {
        out[i] = 0;
    }

    /* 0x1e0a9a8 defaults: vibration 3 (75), axis/trigger selectors, rate 500 Hz. */
    out[G7_PROFILE_OFF_VIB_L_GRIP] = 75;
    out[G7_PROFILE_OFF_VIB_R_GRIP] = 75;
    out[G7_PROFILE_OFF_VIB_L_TRIG] = 75;
    out[G7_PROFILE_OFF_VIB_R_TRIG] = 75;
    out[G7_PROFILE_OFF_AXIS_MODE] = 0;
    out[G7_PROFILE_OFF_AXIS_MODE + 1] = 0;
    out[G7_PROFILE_OFF_TRIG_MODE] = 1;
    out[G7_PROFILE_OFF_TRIG_1] = 50;
    out[G7_PROFILE_OFF_TRIG_2] = 50;
    out[0x29] = 0;
    out[0x2a] = 2;
    out[G7_PROFILE_OFF_REPORT_RATE] = G7_PROFILE_RATE_500;

    /* 0x1e0a9e8: slots 0..15 threshold 10, identity mapping. */
    for (unsigned k = 0; k < 16; k++) {
        out[G7_PROFILE_BUTTON_BASE + G7_PROFILE_BUTTON_STRIDE * k +
            G7_PROFILE_DESC_VALUE] = 10;
    }

    /* 0x1e0aaaa: extra slots k=16..19 -> IDs 17, 31, 18, 32 remapped to self. */
    for (unsigned k = 16; k < G7_PROFILE_BUTTON_SLOTS; k++) {
        uint8_t *p = &out[G7_PROFILE_BUTTON_BASE + G7_PROFILE_BUTTON_STRIDE * k];
        p[G7_PROFILE_DESC_VALUE] = 10;
        p[G7_PROFILE_DESC_REMAP] = 1;
        p[G7_PROFILE_DESC_ACTION0] = k_slot_ids[k];
    }

    /* 0x1e0aa42: two trigger descriptors (0xcc / 0xe8). */
    for (unsigned t = 0; t < 2; t++) {
        uint8_t *p = &out[G7_PROFILE_TRIG_BASE + G7_PROFILE_TRIG_STRIDE * t];
        p[1] = 10; p[2] = 1; p[3] = 5; p[4] = 95; p[5] = 0; p[6] = 100;
        p[12] = 1; p[13] = 10; p[14] = 90;
    }

    /* 0x1e0aaf4: two stick axis descriptors (0x13c / 0x15c). */
    for (unsigned s = 0; s < 2; s++) {
        uint8_t *p = &out[G7_PROFILE_STICK_L_BASE + G7_PROFILE_STICK_STRIDE * s];
        p[0] = 1; p[2] = 1; p[G7_PROFILE_STICK_DEADZONE] = 10;
        p[4] = 100; p[5] = 0; p[6] = 100;
    }

    /* 0x1e0ab40: two action descriptors (0x19c / 0x1be). */
    {
        uint8_t *p = &out[G7_PROFILE_ACTION_L_BASE];
        p[0] = 0; p[7] = 1; p[8] = 0; p[9] = 100; p[10] = 0; p[11] = 100;
    }
    {
        uint8_t *p = &out[G7_PROFILE_ACTION_R_BASE];
        p[0] = 0; p[3] = 1; p[4] = 5; p[5] = 100; p[6] = 0; p[7] = 100;
    }
    return 0;
}

int g7_profile_set_remap(uint8_t *profile, uint8_t button_id, uint8_t action)
{
    if (profile == 0) {
        return -1;
    }
    uint32_t off = g7_profile_button_offset(button_id);
    if (off == G7_PROFILE_INVALID_OFFSET) {
        return -1;
    }
    g7_action_t decoded;
    if (!g7_action_decode(action, &decoded)) {
        return -1;
    }
    uint8_t *p = &profile[off];
    p[G7_PROFILE_DESC_REMAP] = 1;
    p[G7_PROFILE_DESC_ACTION0] = action;
    p[G7_PROFILE_DESC_ACTION1] = 0;
    p[G7_PROFILE_DESC_ACTION2] = 0;
    return 0;
}

int g7_profile_reset_remap(uint8_t *profile, uint8_t button_id)
{
    if (profile == 0) {
        return -1;
    }
    uint32_t off = g7_profile_button_offset(button_id);
    if (off == G7_PROFILE_INVALID_OFFSET) {
        return -1;
    }
    uint8_t *p = &profile[off];
    p[G7_PROFILE_DESC_REMAP] = 0;
    p[G7_PROFILE_DESC_ACTION0] = 0;
    p[G7_PROFILE_DESC_ACTION1] = 0;
    p[G7_PROFILE_DESC_ACTION2] = 0;
    return 0;
}

int g7_profile_set_vibration(uint8_t *profile, unsigned motor, uint8_t level)
{
    if (profile == 0 || motor > 3 ||
        level > G7_PROFILE_VIB_MAX_LEVEL) {
        return -1;
    }
    profile[G7_PROFILE_OFF_VIB_L_GRIP + motor] =
        (uint8_t)(level * G7_PROFILE_VIB_STEP);
    return 0;
}

int g7_profile_set_report_rate(uint8_t *profile, uint16_t hz)
{
    if (profile == 0) {
        return -1;
    }
    uint8_t value;
    switch (hz) {
    case 250: value = G7_PROFILE_RATE_250; break;
    case 500: value = G7_PROFILE_RATE_500; break;
    case 1000: value = G7_PROFILE_RATE_1000; break;
    default: return -1;
    }
    profile[G7_PROFILE_OFF_REPORT_RATE] = value;
    return 0;
}

int g7_profile_set_stick_deadzone(uint8_t *profile, unsigned stick, uint8_t value)
{
    if (profile == 0 || stick > 1 || value > 100) {
        return -1;
    }
    uint32_t base = stick == 0 ? G7_PROFILE_STICK_L_BASE
                               : G7_PROFILE_STICK_R_BASE;
    profile[base + G7_PROFILE_STICK_DEADZONE] = value;
    return 0;
}
