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

#endif /* G7_ACTION_H */
