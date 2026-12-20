#include "g7_input.h"

static void out_zero(g7_output_t *out)
{
    uint8_t *p = (uint8_t *)out;
    for (unsigned i = 0; i < sizeof(*out); i++) {
        p[i] = 0;
    }
}

void g7_profile_clear(g7_profile_t *profile)
{
    for (unsigned i = 0; i < G7_BTN_COUNT; i++) {
        profile->bindings[i].kind = G7_TARGET_NONE;
        profile->bindings[i].code = 0;
    }
}

void g7_profile_default(g7_profile_t *profile)
{
    g7_profile_clear(profile);
    for (unsigned i = 0; i < G7_BTN_COUNT; i++) {
        profile->bindings[i].kind = G7_TARGET_GAMEPAD;
        profile->bindings[i].code = (uint16_t)i;
    }
}

static int kbd_has_key(const g7_output_t *out, uint8_t usage)
{
    for (unsigned i = 0; i < out->kbd_key_count; i++) {
        if (out->kbd_keys[i] == usage) {
            return 1;
        }
    }
    return 0;
}

static void kbd_add_key(g7_output_t *out, uint8_t usage)
{
    if (usage == 0 || kbd_has_key(out, usage) || out->kbd_key_count >= 10) {
        return;
    }
    out->kbd_keys[out->kbd_key_count++] = usage;
}

void g7_map_input(const g7_profile_t *profile, const g7_input_t *in, g7_output_t *out)
{
    out_zero(out);
    out->lx = in->lx;
    out->ly = in->ly;
    out->rx = in->rx;
    out->ry = in->ry;
    out->lt = in->lt;
    out->rt = in->rt;

    for (unsigned i = 0; i < G7_BTN_COUNT; i++) {
        if ((in->buttons & G7_BIT(i)) == 0) {
            continue;
        }
        const g7_binding_t *b = &profile->bindings[i];
        switch ((g7_target_kind_t)b->kind) {
        case G7_TARGET_GAMEPAD:
            if (b->code < 32) {
                out->gamepad_buttons |= G7_BIT(b->code);
            }
            break;
        case G7_TARGET_KEYBOARD:
            if ((b->code & 0xFF00u) == 0x0700u) {
                /* modifier usage 0xE0..0xE7 encoded as 0x07E0..0x07E7 */
                out->kbd_modifiers |= (uint8_t)(1u << (b->code - 0x07E0u));
            } else {
                kbd_add_key(out, (uint8_t)b->code);
            }
            break;
        case G7_TARGET_MOUSE:
            out->mouse_buttons |= (uint8_t)b->code;
            break;
        case G7_TARGET_CONSUMER:
            if (b->code != 0 && out->consumer_count < 2) {
                int dup = 0;
                for (unsigned j = 0; j < out->consumer_count; j++) {
                    if (out->consumer[j] == b->code) {
                        dup = 1;
                    }
                }
                if (!dup) {
                    out->consumer[out->consumer_count++] = (uint16_t)b->code;
                }
            }
            break;
        case G7_TARGET_MOUSE_WHEEL:
            if (b->code == 0xFFFFu) {
                out->wheel--;
            } else {
                out->wheel = (int8_t)(out->wheel + (int8_t)b->code);
            }
            break;
        default:
            break;
        }
    }
}
