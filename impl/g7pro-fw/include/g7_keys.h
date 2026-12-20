#ifndef G7_KEYS_H
#define G7_KEYS_H

#include <stdint.h>

/* Electrical key-scan words and logical input mapping, recovered from stock
 * controller v2.55 (notes/07-stock-firmware-re-map.md §4.2):
 *   key1 = dword at 0xf980+0x5d8 (phases 1..5 + pre-phase direct reads)
 *   key2 = dword at 0xf980+0x5e4 (bit0 = PA11 high, bit1 = PA2 high)
 *
 * Polarity: bits 0..11, 19..24, 28..30 are set when the scanned pin is low
 * (pull-up matrix); bits 14..17 are set when PA15/PR0/PB2/PB1 are high and
 * bit18 when PB11 is low.
 *
 * Confirmed physical labels from the stock power-on log handler and report
 * builders (PS-style names used by GameSir's shared firmware with Xbox
 * equivalents):
 *   bit4  = L1 (LB)          bit5  = R1 (RB)
 *   bit6  = L3 (left stick click, ID7)
 *   bit7  = R3 (right stick click, ID8)
 *   bit14 = Cross / A        bit15 = Circle / B
 *   bit16 = Square / X       bit17 = Triangle / Y
 *   bit18 = Home / PS        bit19 = Share / View / Back (ID14)
 *   bit20 = Options / Start / Menu (ID15)
 *   bit22 = M / function key (not a logical ID; M+d-pad combos in boot-RAM)
 *   bits 0..3 map to the D-pad via the stock hat table (up/down/left/right).
 *   bits 8,9,10,11,21 = extra remappable IDs 17,31,18,32 (profile slots
 *   k=16..19 assigned in that order) and ID16 (physical label open).
 *   key2 bits 0/1 (PA11/PA2 high) are not logical IDs; only exported as report
 *   flag bits 0x20/0x40 in the b[141]==7 telemetry tail. */

#define G7_KEY1_BIT(n) (1u << (n))

#define G7_KEY1_DPAD_UP     G7_KEY1_BIT(0)
#define G7_KEY1_DPAD_DOWN   G7_KEY1_BIT(1)
#define G7_KEY1_DPAD_LEFT   G7_KEY1_BIT(2)
#define G7_KEY1_DPAD_RIGHT  G7_KEY1_BIT(3)
#define G7_KEY1_L1          G7_KEY1_BIT(4)
#define G7_KEY1_R1          G7_KEY1_BIT(5)
#define G7_KEY1_L3          G7_KEY1_BIT(6)
#define G7_KEY1_R3          G7_KEY1_BIT(7)
#define G7_KEY1_TRIGGER1    G7_KEY1_BIT(12)   /* virtual analog full-press */
#define G7_KEY1_TRIGGER2    G7_KEY1_BIT(13)
#define G7_KEY1_CROSS       G7_KEY1_BIT(14)
#define G7_KEY1_CIRCLE      G7_KEY1_BIT(15)
#define G7_KEY1_SQUARE      G7_KEY1_BIT(16)
#define G7_KEY1_TRIANGLE    G7_KEY1_BIT(17)
#define G7_KEY1_HOME        G7_KEY1_BIT(18)
#define G7_KEY1_SHARE       G7_KEY1_BIT(19)
#define G7_KEY1_OPTIONS     G7_KEY1_BIT(20)
#define G7_KEY1_EXTRA16     G7_KEY1_BIT(21)
#define G7_KEY1_M           G7_KEY1_BIT(22)   /* M/function key, not a logical ID */
#define G7_KEY1_EXTRA17     G7_KEY1_BIT(8)
#define G7_KEY1_EXTRA18     G7_KEY1_BIT(10)
#define G7_KEY1_EXTRA31     G7_KEY1_BIT(9)
#define G7_KEY1_EXTRA32     G7_KEY1_BIT(11)
#define G7_KEY1_ENDSTOP1    G7_KEY1_BIT(29)   /* PR1 low, phase 1 */
#define G7_KEY1_ENDSTOP2    G7_KEY1_BIT(30)   /* PB9 low, phase 1 */

#define G7_KEY2_PA11        (1u << 0)
#define G7_KEY2_PA2         (1u << 1)

/* Logical input IDs 1..32 (bit index = id - 1 in g7_logical_mask_t). */
enum {
    G7_ID_DPAD_UP = 1,
    G7_ID_DPAD_DOWN,
    G7_ID_DPAD_LEFT,
    G7_ID_DPAD_RIGHT,
    G7_ID_L1,
    G7_ID_R1,
    G7_ID_7,
    G7_ID_8,
    G7_ID_CROSS,
    G7_ID_CIRCLE,
    G7_ID_SQUARE,
    G7_ID_TRIANGLE,
    G7_ID_HOME,
    G7_ID_SHARE,
    G7_ID_OPTIONS,
    G7_ID_16,
    G7_ID_17,
    G7_ID_18,
    G7_ID_TRIGGER1,
    G7_ID_TRIGGER2,
    G7_ID_31 = 31,
    G7_ID_32 = 32,
    G7_ID_COUNT = 32
};

#define G7_ID_BIT(id) (1u << ((id) - 1u))

/* Physical / Xbox-style aliases for the stock PS-style IDs. */
#define G7_ID_L3      G7_ID_7
#define G7_ID_R3      G7_ID_8
#define G7_ID_A       G7_ID_CROSS
#define G7_ID_B       G7_ID_CIRCLE
#define G7_ID_X       G7_ID_SQUARE
#define G7_ID_Y       G7_ID_TRIANGLE
#define G7_ID_VIEW    G7_ID_SHARE     /* ID14 = Back/View/Share */
#define G7_ID_MENU    G7_ID_OPTIONS   /* ID15 = Start/Menu/Options */
#define G7_ID_EXTRA16 G7_ID_16
#define G7_ID_EXTRA17 G7_ID_17
#define G7_ID_EXTRA18 G7_ID_18
#define G7_ID_EXTRA31 G7_ID_31
#define G7_ID_EXTRA32 G7_ID_32

/* Key2 bits (not logical IDs; report-flag exports only). */

/* Raw key-scan decoder (stock 0x1e08d00 phase scan).
 *
 * A snapshot records the pin levels seen by the target scanner. Each mask
 * uses bit=1 for a pin reading HIGH; g7_keys_decode_scan() applies the
 * stock polarity (matrix bits set on LOW, pre-phase direct bits set on HIGH
 * except PB11 low -> bit18, key2 bits set on HIGH).
 *
 *   pre        : PA15, PR0, PB2, PB1, PB11 (read before phase 1)
 *   phase[0..4]: phases 1..5 (PB8, PA4, PA5, PA7, PA13 driven low in turn)
 *   key2       : PA11, PA2 (read after phase 5)
 *   extra_bit28: virtual OR term ORed into key1 bit 28 by stock
 *                (dword[0xf980+0x1bf0]!=0 && h[0xf980+0x1cc4]!=0)
 */
#define G7_KEY_PIN_PA15  (1u << 0)
#define G7_KEY_PIN_PR0   (1u << 1)
#define G7_KEY_PIN_PB2   (1u << 2)
#define G7_KEY_PIN_PB1   (1u << 3)
#define G7_KEY_PIN_PB11  (1u << 4)
#define G7_KEY_PIN_PC0   (1u << 5)
#define G7_KEY_PIN_PR1   (1u << 6)
#define G7_KEY_PIN_PB9   (1u << 7)
#define G7_KEY_PIN_PC7   (1u << 8)
#define G7_KEY_PIN_PC1   (1u << 9)
#define G7_KEY_PIN_PC2   (1u << 10)
#define G7_KEY_PIN_PA11  (1u << 11)
#define G7_KEY_PIN_PA2   (1u << 12)

typedef struct {
    uint32_t pre;
    uint32_t phase[5];
    uint32_t key2;
    uint8_t  extra_bit28;
} g7_key_scan_snapshot_t;

typedef struct {
    uint32_t key1;
    uint32_t key2;
} g7_key_scan_t;

void g7_keys_decode_scan(const g7_key_scan_snapshot_t *snap, g7_key_scan_t *out);

/* Profile hotkey combos (boot-RAM 0x1e589ac..0x1e58af2): M + face button
 * selects profile 1..4; first match in this order. */
#define G7_KEY1_HOTKEY_PROFILE1 (G7_KEY1_M | G7_KEY1_TRIANGLE)
#define G7_KEY1_HOTKEY_PROFILE2 (G7_KEY1_M | G7_KEY1_CIRCLE)
#define G7_KEY1_HOTKEY_PROFILE3 (G7_KEY1_M | G7_KEY1_CROSS)
#define G7_KEY1_HOTKEY_PROFILE4 (G7_KEY1_M | G7_KEY1_SQUARE)

/* Returns 1..4 when accepted key1 holds a profile hotkey combo, else 0. */
uint8_t g7_keys_profile_hotkey(uint32_t key1);

/* Raw (level) logical state: IDs 1..32 from key1 (stock table 1, 0x1e1b82c). */
uint32_t g7_keys_logical_mask(uint32_t key1);

/* Newly-pressed (edge) logical state: stock table 2 (0x1e1b890) tests
 * key1 & changed, where changed is the debounce tracker's edge word. */
uint32_t g7_keys_edge_mask(uint32_t key1, uint32_t changed);

/* Stock hat table 0x1e595a0: 4-bit dpad mask (bits 0..3) -> HID hat value
 * 0..7, 0xF = neutral. */
uint8_t g7_keys_hat(uint8_t dpad_mask);

/* Debounce / edge tracker matching stock 0x1e16e18 state:
 *   timer        = b[0xf980+0x98]
 *   changed      = dword[0xf980+0x5d4]
 *   accepted     = dword[0xf980+0x5dc] (previous accepted key1)
 *   prev_sample  = dword[0xf980+0x5e0] (previous sample used for XOR)
 *   bit14_level  = b[0xf980+0x25fe] (Cross level)
 *   bit14_sticky = b[0xf980+0x25ff] (Cross newly-pressed sticky edge)
 *   combo_flag   = b[0xf980+0x2d] (toggled when bits 7+19 newly pressed together) */
typedef struct {
    uint8_t  timer;
    uint8_t  bit14_level;
    uint8_t  bit14_sticky;
    uint8_t  combo_flag;
    uint32_t changed;
    uint32_t accepted;
    uint32_t prev_sample;
} g7_key_debounce_t;

void g7_key_debounce_init(g7_key_debounce_t *st);

/* Advance one joypad tick with the current key1 sample; returns the `changed`
 * edge word for that tick (also stored in st->changed). */
uint32_t g7_key_debounce_step(g7_key_debounce_t *st, uint32_t key1);

#endif /* G7_KEYS_H */
