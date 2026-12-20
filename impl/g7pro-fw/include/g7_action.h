#ifndef G7_ACTION_H
#define G7_ACTION_H

#include <stdint.h>
#include "g7_input.h"

/* Stock profile remap action-byte decoder (0x1e1aaca dispatcher and its
 * tables, notes/07-stock-firmware-re-map.md §4.12.2):
 *   1..32    logical output/gamepad fields (stock 0x1e1a4c0)
 *   50..148  keyboard usages and modifiers (0x1e1a6ae; 104/115-118/120/121
 *            are modifiers, mapped to stock modifier bit indices 0..6)
 *   149..155 consumer usages (0x1e1a670)
 *   200..204 mouse buttons (0x1e1aa58; HID button mask bits)
 *   205/206  wheel up/down
 *   230/231  misc max-update destinations h[0x11644]/h[0x11646]
 *   others   no-op */

typedef enum {
    G7_ACT_NONE = 0,
    G7_ACT_LOGICAL,       /* code = stock logical output ID 1..32 */
    G7_ACT_KBD_KEY,       /* code = HID keyboard usage */
    G7_ACT_KBD_MOD,       /* code = modifier bit index 0..6 (LCTL..RALT) */
    G7_ACT_CONSUMER,      /* code = HID consumer page usage */
    G7_ACT_MOUSE_BTN,     /* code = HID mouse button mask (1,2,4,8,16) */
    G7_ACT_MOUSE_WHEEL,   /* code = 1 (up) or 0xFFFF (down) */
    G7_ACT_MISC           /* code = 0 -> h[0x11644], 1 -> h[0x11646] */
} g7_action_kind_t;

typedef struct {
    uint8_t  kind;
    uint16_t code;
} g7_action_t;

/* Decode one stock action byte. Returns 1 if recognized (misc included),
 * 0 for no-op/unknown. */
int g7_action_decode(uint8_t action, g7_action_t *out);

/* Translate an action byte into a clean-room profile binding. Logical
 * actions map to G7_TARGET_GAMEPAD code=id-1; keyboard/consumer/mouse map to
 * their target kinds; misc returns 0 (caller handles separately). */
int g7_action_to_binding(uint8_t action, g7_binding_t *out);

/* ---------------------------------------------------------------------------
 * Stock profile struct layout (profiles 1..5, 0x1E0 bytes each).
 *
 * Verified from controller v2.55 disassembly (notes/07-stock-firmware-re-map.md
 * §4.12.2) and independently cross-checked against OpenSir's host-side GIP
 * settings capture (notes/10-opensir-cross-check.md).
 * ------------------------------------------------------------------------- */

#define G7_PROFILE_SIZE            0x1E0u
#define G7_PROFILE_COUNT           5u

/* Scalar fields (offsets relative to profile[0]). */
#define G7_PROFILE_OFF_VIB_L_GRIP  0x20u
#define G7_PROFILE_OFF_VIB_R_GRIP  0x21u
#define G7_PROFILE_OFF_VIB_L_TRIG  0x22u
#define G7_PROFILE_OFF_VIB_R_TRIG  0x23u
#define G7_PROFILE_OFF_AXIS_MODE   0x24u /* +0x24/+0x25 axis selector bytes */
#define G7_PROFILE_OFF_TRIG_MODE   0x26u
#define G7_PROFILE_OFF_TRIG_1      0x27u
#define G7_PROFILE_OFF_TRIG_2      0x28u
#define G7_PROFILE_OFF_REPORT_RATE 0x30u

/* Vibration level 0..4 is stored as level * 25 (stock default 3 -> 75). */
#define G7_PROFILE_VIB_STEP        25u
#define G7_PROFILE_VIB_MAX_LEVEL   4u

/* Report-rate byte at +0x30: 1 = 500 Hz (stock default), 2 = 1000 Hz,
 * 0 = 250 Hz (inferred from OpenSir, not yet measured on stock v2.55). */
#define G7_PROFILE_RATE_250        0u
#define G7_PROFILE_RATE_500        1u
#define G7_PROFILE_RATE_1000       2u

/* Button remap descriptors: 20 x 7-byte slots at 0x40..0xcb. */
#define G7_PROFILE_BUTTON_BASE     0x40u
#define G7_PROFILE_BUTTON_STRIDE   7u
#define G7_PROFILE_BUTTON_SLOTS    20u

/* Field indices within one 7-byte slot P = profile + BASE + STRIDE*k. */
#define G7_PROFILE_DESC_TYPE       0u /* 0 default, 1 custom toggle */
#define G7_PROFILE_DESC_VALUE      1u /* threshold/timing (default 10) */
#define G7_PROFILE_DESC_REMAP      2u /* 0 identity, 1 execute action bytes */
#define G7_PROFILE_DESC_ACTION0    3u /* stock action code, see g7_action_decode */
#define G7_PROFILE_DESC_ACTION1    4u
#define G7_PROFILE_DESC_ACTION2    5u
#define G7_PROFILE_DESC_LATCH      6u /* latch enable */

/* Trigger descriptors: 2 x 0x1C bytes at 0xcc / 0xe8 (NOT at 0x19c/0x1be).
 * Their remap enable is at +7, action bytes at +8..10, latch enable at +11. */
#define G7_PROFILE_TRIG_BASE       0xCCu
#define G7_PROFILE_TRIG_STRIDE     0x1Cu
#define G7_PROFILE_TRIG_REMAP      7u
#define G7_PROFILE_TRIG_ACTION0    8u
#define G7_PROFILE_TRIG_LATCH      11u

/* Stick axis blocks: 0x20 bytes at 0x13c (left) / 0x15c (right).
 * Byte +3 is the inner deadzone (stock default 10). */
#define G7_PROFILE_STICK_L_BASE    0x13Cu
#define G7_PROFILE_STICK_R_BASE    0x15Cu
#define G7_PROFILE_STICK_STRIDE    0x20u
#define G7_PROFILE_STICK_DEADZONE  3u

/* Action-descriptor blocks at 0x19c / 0x1be (misidentified as triggers by
 * OpenSir's guessed layout). */
#define G7_PROFILE_ACTION_L_BASE   0x19Cu
#define G7_PROFILE_ACTION_R_BASE   0x1BEu

#define G7_PROFILE_INVALID_OFFSET  0xFFFFFFFFu

/* Slot -> stock button ID (action code 1..32). Slots 0..15 = IDs 1..16;
 * slot 16 = ID17; slot 17 = ID31; slot 18 = ID18; slot 19 = ID32.
 * Returns 0 if slot >= G7_PROFILE_BUTTON_SLOTS. */
uint8_t g7_profile_button_for_slot(unsigned slot);

/* Stock button ID (1..32) -> slot 0..19, or -1 if out of range. */
int g7_profile_slot_for_button(uint8_t button_id);

/* Byte offset of a button's descriptor (G7_PROFILE_DESC_TYPE) inside a
 * 0x1E0 profile, or G7_PROFILE_INVALID_OFFSET for invalid IDs. */
uint32_t g7_profile_button_offset(uint8_t button_id);

/* Fill `out` with the stock v2.55 default profile bytes (0x1E0 bytes).
 * Returns 0 on success, -1 if out is NULL. */
int g7_profile_init_defaults(uint8_t *out);

/* Remap a button to one stock action byte (validated by g7_action_decode),
 * setting remap enable = 1, action bytes = {action,0,0}. Leaves type, value
 * and latch untouched. Returns 0 on success, -1 on invalid input. */
int g7_profile_set_remap(uint8_t *profile, uint8_t button_id, uint8_t action);

/* Restore a button to identity: remap enable and action bytes cleared.
 * Returns 0 on success, -1 on invalid input. */
int g7_profile_reset_remap(uint8_t *profile, uint8_t button_id);

/* motors: 0 = left grip, 1 = right grip, 2 = left trigger, 3 = right trigger.
 * level: 0..4, stored as level*25. Returns 0 on success, -1 on bad input. */
int g7_profile_set_vibration(uint8_t *profile, unsigned motor, uint8_t level);

/* hz: 250, 500 or 1000. Returns 0 on success, -1 on bad input. */
int g7_profile_set_report_rate(uint8_t *profile, uint16_t hz);

/* stick: 0 = left, 1 = right; value: 0..100. Returns 0 or -1. */
int g7_profile_set_stick_deadzone(uint8_t *profile, unsigned stick, uint8_t value);

#endif /* G7_ACTION_H */
