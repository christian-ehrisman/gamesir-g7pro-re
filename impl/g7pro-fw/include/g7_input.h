#ifndef G7_INPUT_H
#define G7_INPUT_H

#include <stdint.h>
#include "g7_hal.h"

/* Logical inputs on the G7 Pro (plus room for extras). */
enum {
    G7_BTN_DPAD_UP = 0,
    G7_BTN_DPAD_DOWN,
    G7_BTN_DPAD_LEFT,
    G7_BTN_DPAD_RIGHT,
    G7_BTN_LB,
    G7_BTN_RB,
    G7_BTN_LS,
    G7_BTN_RS,
    G7_BTN_A,
    G7_BTN_B,
    G7_BTN_X,
    G7_BTN_Y,
    G7_BTN_HOME,
    G7_BTN_VIEW,
    G7_BTN_MENU,
    G7_BTN_SHARE,
    G7_BTN_L4,
    G7_BTN_R4,
    G7_BTN_L5,
    G7_BTN_R5,
    G7_BTN_M,
    G7_BTN_LT,
    G7_BTN_RT,
    G7_BTN_COUNT
};

#define G7_BIT(n) (1u << (n))

/* Output targets a physical button can be bound to. Keyboard codes are HID
 * usage IDs (page 0x07); mouse codes are the 5-button mask bits. */
typedef enum {
    G7_TARGET_NONE = 0,
    G7_TARGET_GAMEPAD,    /* code = G7_BTN_* */
    G7_TARGET_KEYBOARD,   /* code = HID keyboard usage */
    G7_TARGET_MOUSE,      /* code = 1 << button index */
    G7_TARGET_LAYER,      /* code = layer number (reserved for engine) */
    G7_TARGET_CONSUMER,   /* code = HID consumer usage (0x0C page) */
    G7_TARGET_MOUSE_WHEEL /* code = 1 (up) or 0xFFFF (down) */
} g7_target_kind_t;

typedef struct {
    uint8_t  kind;
    uint16_t code;
} g7_binding_t;

typedef struct {
    g7_binding_t bindings[G7_BTN_COUNT];
} g7_profile_t;

typedef struct {
    uint32_t gamepad_buttons; /* logical gamepad button bits */
    uint8_t  kbd_modifiers;   /* HID modifier byte */
    uint8_t  kbd_keys[10];    /* HID keyboard usage IDs, 0 = empty (10 slots) */
    uint8_t  kbd_key_count;
    uint8_t  mouse_buttons;   /* 5-button mask */
    int16_t  mouse_dx, mouse_dy;
    int8_t   wheel;
    uint16_t consumer[2];     /* HID consumer page usages */
    uint8_t  consumer_count;
    int16_t  lx, ly, rx, ry;
    uint8_t  lt, rt;
} g7_output_t;

/* Fill a profile with identity gamepad bindings. */
void g7_profile_default(g7_profile_t *profile);
void g7_profile_clear(g7_profile_t *profile);

/* Map one raw input snapshot through a profile. */
void g7_map_input(const g7_profile_t *profile, const g7_input_t *in, g7_output_t *out);

#endif
