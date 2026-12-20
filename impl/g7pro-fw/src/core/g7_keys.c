#include "g7_keys.h"

/* Stock logical-ID -> key1 bit(s) mapping (query tables 0x1e1b82c / 0x1e1b890):
 * IDs 1..7 = bits 0..6, ID8 = bit7, ID9..16 = bits 14..21,
 * ID17 = bit8, ID18 = bit10, ID19 = bit12|bit29, ID20 = bit13|bit30,
 * ID31 = bit9, ID32 = bit11; IDs 21..30 are invalid (always 0). */
static uint32_t id_source_bit(uint8_t id)
{
    if (id >= 1 && id <= 7) {
        return G7_KEY1_BIT(id - 1);
    }
    switch (id) {
    case 8:  return G7_KEY1_BIT(7);
    case 9:  return G7_KEY1_BIT(14);
    case 10: return G7_KEY1_BIT(15);
    case 11: return G7_KEY1_BIT(16);
    case 12: return G7_KEY1_BIT(17);
    case 13: return G7_KEY1_BIT(18);
    case 14: return G7_KEY1_BIT(19);
    case 15: return G7_KEY1_BIT(20);
    case 16: return G7_KEY1_BIT(21);
    case 17: return G7_KEY1_BIT(8);
    case 18: return G7_KEY1_BIT(10);
    case 19: return G7_KEY1_BIT(12) | G7_KEY1_BIT(29);
    case 20: return G7_KEY1_BIT(13) | G7_KEY1_BIT(30);
    case 31: return G7_KEY1_BIT(9);
    case 32: return G7_KEY1_BIT(11);
    default: return 0;
    }
}

uint8_t g7_keys_profile_hotkey(uint32_t key1)
{
    if ((key1 & G7_KEY1_HOTKEY_PROFILE1) == G7_KEY1_HOTKEY_PROFILE1) {
        return 1;
    }
    if ((key1 & G7_KEY1_HOTKEY_PROFILE2) == G7_KEY1_HOTKEY_PROFILE2) {
        return 2;
    }
    if ((key1 & G7_KEY1_HOTKEY_PROFILE3) == G7_KEY1_HOTKEY_PROFILE3) {
        return 3;
    }
    if ((key1 & G7_KEY1_HOTKEY_PROFILE4) == G7_KEY1_HOTKEY_PROFILE4) {
        return 4;
    }
    return 0;
}

uint32_t g7_keys_logical_mask(uint32_t key1)
{
    uint32_t out = 0;
    for (uint8_t id = 1; id <= G7_ID_COUNT; id++) {
        uint32_t src = id_source_bit(id);
        if (src != 0 && (key1 & src) != 0) {
            out |= G7_ID_BIT(id);
        }
    }
    return out;
}

uint32_t g7_keys_edge_mask(uint32_t key1, uint32_t changed)
{
    return g7_keys_logical_mask(key1 & changed);
}

uint8_t g7_keys_hat(uint8_t dpad_mask)
{
    static const uint8_t table[16] = {
        0xFu, 0x0u, 0x4u, 0x0u, 0x6u, 0x7u, 0x5u, 0x7u,
        0x2u, 0x1u, 0x3u, 0x1u, 0x6u, 0xFu, 0x5u, 0x7u
    };
    return table[dpad_mask & 0x0Fu];
}

void g7_key_debounce_init(g7_key_debounce_t *st)
{
    st->timer = 0;
    st->bit14_level = 0;
    st->bit14_sticky = 0;
    st->combo_flag = 0;
    st->changed = 0;
    st->accepted = 0;
    st->prev_sample = 0;
}

uint32_t g7_key_debounce_step(g7_key_debounce_t *st, uint32_t key1)
{
    /* r4 = timer - 1 when timer != 0, else 0. */
    uint8_t r4 = (st->timer != 0) ? (uint8_t)(st->timer - 1u) : 0u;
    if (st->timer != 0) {
        st->timer = r4;
    }
    st->changed = 0;

    if (key1 != st->accepted) {
        /* New sample accepted; restart settle window, no edges yet. */
        st->accepted = key1;
        st->timer = 10;
    } else if (r4 == 0) {
        /* Settle window expired: emit diff vs previous emitted sample. */
        st->timer = 10;
        st->changed = key1 ^ st->prev_sample;
        st->prev_sample = key1;
        /* Toggle combo flag when bits 7 and 19 are held and at least one
         * of them changed in this window (stock 0x1e16e54..0x1e16e76). */
        if ((st->changed & 0x80080u) != 0u &&
            (key1 & 0x80080u) == 0x80080u) {
            st->combo_flag = st->combo_flag ? 0u : 1u;
        }
    }

    /* Bit14 (Cross) level + sticky newly-pressed edge. */
    if ((key1 & G7_KEY1_BIT(14)) != 0) {
        st->bit14_level = 1;
        if ((st->changed & key1 & G7_KEY1_BIT(14)) != 0) {
            st->bit14_sticky = 1;
        }
    } else {
        st->bit14_level = 0;
        st->bit14_sticky = 0;
    }

    return st->changed;
}
