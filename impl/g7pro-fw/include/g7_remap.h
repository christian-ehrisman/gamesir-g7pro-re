#ifndef G7_REMAP_H
#define G7_REMAP_H

#include <stdint.h>
#include "g7_hal.h"
#include "g7_input.h"
#include "g7_gyro.h"

/* Workbench remap model (notes/12 §7, notes/18): profiles x 5 swap sets (L0 base
 * + SHIFT 1..4) x 23 physical inputs x 4 activators (tap, hold, dbl, toggle),
 * per-cell turbo / latch, any input as a HOLD or TOGGLE shift key. A shift key's own
 * bindings are ignored, except in another layer: pressed while that layer is on, and
 * bound there, the press is that binding (e.g. hold R4 = SHIFT1, then L4 = SHIFT2 key
 * bound to left click in SHIFT1 clicks; L4 alone still turns SHIFT2 on). Bound in its
 * own layer, it does that binding while it is held (L4 holds Ctrl+Alt and SHIFT2).
 *
 * ---- Config blob v1 (little endian), stored in EEPROM (g7_eemap.h) -------
 *   0  'G' 'C'
 *   2  u8  version (1)
 *   3  u8  profile count (1..4)
 *   4  u16 total length (header included)
 *   6  u16 CRC16-CCITT (init 0xFFFF, poly 0x1021) of bytes [8, length)
 *   8  u8  default profile
 *   9  u8  flags (0)
 *  10  u16 reserved (0)
 *  12  profiles, each:
 *        u8  shift_trigger[4]   input id (G7_BTN_*) or 0xFF = none
 *        u8  shift_mode[4]      0 HOLD, 1 TOGGLE
 *        u16 entry count
 *        entries, 6 bytes each:
 *          u8 layer (0..4), u8 input (G7_BTN_*),
 *          u8 activator (bits 0-1) | turbo bit 4 | latch bit 5,
 *          u8 kind (G7_RK_*), u16 code
 * Version 2 appends a 12-byte gyro block to every profile, after its entries:
 *   u8 mode, act, btn (G7_BTN_* or 0xFF), space, p1, p2, p3, p4, flags, 0, 0, 0
 *   (g7_gyro.h; version 1 = gyro off).
 * Version 3 appends one macro section after the last profile (notes/18):
 *   u8 count (0..8); macro i is M(i+1), the target of G7_RK_MACRO code i; each:
 *     u8 mode (G7_MMODE_*), u8 step count (0..64), u8 name length (0..16),
 *     u16 length ms (0 = the end of the last step; a loop repeats after it),
 *     name (ASCII, shown by the workbench only), then 8-byte steps:
 *     u8 kind (G7_RK_PAD / KBD / MSE / MEDIA, or G7_MK_MOVE_X / Y), u8 0,
 *     u16 code (MOVE: signed mouse counts spread evenly over the step),
 *     u16 start ms, u16 duration ms (from the macro's start).
 * Layer 0: an input without a tap entry outputs nothing (the workbench always
 * sends all 23).  Layers 1-4: an input without any entry inherits its layer-0
 * cell.  The turbo / latch bits of any entry of a cell apply to the cell. */
#define G7_CFG_MAGIC0     'G'
#define G7_CFG_MAGIC1     'C'
#define G7_CFG_VERSION    3u     /* 1 (no gyro) and 2 (no macros) still accepted */
#define G7_CFG_GYRO       12u
#define G7_CFG_HDR        12u
#define G7_CFG_PROF_HDR   10u
#define G7_CFG_ENTRY      6u
#define G7_REMAP_PROFILES 4u
#define G7_REMAP_LAYERS   5u
#define G7_REMAP_NONE_IN  0xFFu

enum { G7_ACT_TAP = 0, G7_ACT_HOLD, G7_ACT_DBL, G7_ACT_TOGGLE, G7_ACT_COUNT };
#define G7_CELL_TURBO 0x01u
#define G7_CELL_LATCH 0x02u

/* Binding kinds in the blob. */
enum {
    G7_RK_NONE = 0,   /* disabled */
    G7_RK_PAD,        /* code: G7_BTN_*, or G7_PAD_LS_UP.. stick directions */
    G7_RK_KBD,        /* code: low byte HID keyboard usage (0xE0..0xE7 = modifiers),
                         high byte HID modifier mask held with it (0x02 L-Shift: '!') */
    G7_RK_MSE,        /* code: G7_MSE_* */
    G7_RK_MEDIA,      /* code: HID consumer usage */
    G7_RK_SHIFT,      /* code: set 1..4, | 0x100 for TOGGLE */
    G7_RK_MACRO,      /* code: macro index 0..7 (M1..M8) */
    G7_RK_SYS,        /* code: G7_SYS_* */
    G7_RK_COUNT
};
enum {
    G7_PAD_LS_UP = 0x40, G7_PAD_LS_DOWN, G7_PAD_LS_LEFT, G7_PAD_LS_RIGHT,
    G7_PAD_RS_UP, G7_PAD_RS_DOWN, G7_PAD_RS_LEFT, G7_PAD_RS_RIGHT
};
enum {
    G7_MSE_LEFT = 1, G7_MSE_RIGHT, G7_MSE_MIDDLE, G7_MSE_BACK, G7_MSE_FORWARD,
    G7_MSE_WHEEL_UP = 0x10, G7_MSE_WHEEL_DOWN,
    G7_MSE_CUR_UP = 0x20, G7_MSE_CUR_DOWN, G7_MSE_CUR_LEFT, G7_MSE_CUR_RIGHT,
    G7_MSE_SNIPER = 0x30, G7_MSE_GYRO_CLUTCH, G7_MSE_GYRO_ENABLE, G7_MSE_GYRO_RECENTER
};
enum { G7_SYS_PROFILE_CYCLE = 1, G7_SYS_HAIR_TOGGLE = 2 };

/* Macros (blob v3).  A macro's binding is "active" while its slot's binding
 * is (tap: while held or for the release pulse; hold; dbl; toggle: while on).
 *   ONCE        starts when it becomes active, stops at the end or when it is
 *               no longer active
 *   HOLD_LOOP   repeats while active
 *   TOGGLE_LOOP each activation starts or stops the repeating
 *   COMPLETE    starts when it becomes active and always plays to the end
 * A new activation restarts ONCE / HOLD_LOOP; COMPLETE ignores it while playing.
 * A tick outputs the steps that are down at its time (start <= t <
 * start + duration) or that started since the previous tick, so a step
 * shorter than the 10 ms app tick (notes/19) still lasts one tick and none
 * is skipped.  A MOVE step's counts are spread over the ticks it covers and
 * always add up exactly.  Everything a macro outputs stops the tick it stops. */
#define G7_MACROS        8u
#define G7_MACRO_STEPS   64u
#define G7_MACRO_NAME    16u
#define G7_MACRO_STEP    8u
#define G7_MACRO_HDR     5u      /* mode, n, name length, u16 length */
enum { G7_MMODE_ONCE = 0, G7_MMODE_HOLD_LOOP, G7_MMODE_TOGGLE_LOOP, G7_MMODE_COMPLETE,
       G7_MMODE_COUNT };
enum { G7_MK_MOVE_X = 0x10, G7_MK_MOVE_Y = 0x11 };   /* macro steps only */

typedef struct {
    const uint8_t *step;   /* G7_MACRO_STEP bytes each, inside the live blob */
    uint8_t n;
    uint8_t mode;
    uint32_t total;        /* ms: the cycle length (its length, or the end of the last step) */
} g7_rmacro_t;

typedef struct {
    uint8_t on;
    uint32_t t0;           /* start of the current cycle */
    int32_t last;          /* ms since t0 at the previous tick, -1 before the first */
} g7_mplay_t;

/* Timing (notes/16): spec says LONG HOLD > 180 ms, DOUBLE TAP < 140 ms. */
#define G7_REMAP_HOLD_MS    180u
#define G7_REMAP_DBL_MS     140u
#define G7_REMAP_PULSE_MS   40u    /* a resolved tap is sent for this long */
#define G7_REMAP_TURBO_MS   50u    /* 20 Hz: on 25 ms, off 25 ms */
#define G7_REMAP_CURSOR     8      /* cursor-key mouse counts per 10 ms (800/s at any tick rate) */

typedef struct {
    uint8_t kind;
    uint16_t code;
} g7_rbind_t;

typedef struct {
    uint8_t set;      /* bit per activator present */
    uint8_t flags;    /* G7_CELL_* */
    g7_rbind_t b[G7_ACT_COUNT];
} g7_rcell_t;

typedef struct {
    uint8_t shift_trig[4];
    uint8_t shift_mode[4];
    g7_rcell_t cell[G7_REMAP_LAYERS][G7_BTN_COUNT];
    g7_gyro_cfg_t gyro;
} g7_rprofile_t;

typedef struct {
    uint8_t phase;
    uint8_t layer;     /* layer captured at press */
    uint8_t toggled;   /* toggle activator on */
    uint8_t latched;   /* latched activator bits */
    uint8_t prev_eff;  /* effective activator bits last tick (edges) */
    uint32_t t0;
    uint32_t pulse_until;
} g7_rkey_t;

/* Events for the target (edge-triggered). */
#define G7_REMAP_EV_PROFILE_CYCLE 0x01u
#define G7_REMAP_EV_HAIR_TOGGLE   0x02u

typedef struct {
    g7_rprofile_t prof;
    g7_rkey_t key[G7_BTN_COUNT];
    uint32_t prev_buttons;
    uint8_t shift_hold;      /* bits 0-3: hold-active shift sets (trigger keys) */
    uint8_t shift_tog;       /* bits 0-3: toggled shift sets */
    uint8_t bind_hold;       /* bits 0-3: shift sets held by SHIFT bindings (last tick) */
    uint32_t as_key;         /* shift buttons pressed while another layer that binds them was on:
                                they act as that binding until released (G7_BIT(input)) */
    uint8_t layer;           /* current layer 0..4 */
    uint8_t events;          /* G7_REMAP_EV_* raised this tick */
    uint8_t greq;            /* G7_GREQ_* from MSE 0x30..0x33 bindings this tick */
    uint32_t unsupported;    /* activations of empty macros */
    g7_rmacro_t mac[G7_MACROS];  /* from g7_cfg_macros(); kept by g7_remap_init */
    g7_mplay_t play[G7_MACROS];
    uint8_t mac_level;       /* macros whose binding is active this tick */
    uint8_t mac_prev;        /* ... and last tick */
    uint32_t cur_now;        /* cursor keys: time of the last tick, */
    uint8_t cur_valid;       /* ... set after the first tick, */
    uint8_t cur_frac;        /* ... sub-count carry (tenths) and */
    int16_t cur_step;        /* ... counts this tick (G7_REMAP_CURSOR per 10 ms) */
} g7_remap_t;

/* Blob checks: returns profile count (>=1) if valid, negative on error:
 * -1 short/magic/version, -2 length, -3 CRC, -4 bad profile section,
 * -5 bad entry (layer/input/activator/kind), -7 bad macro section. */
int g7_cfg_validate(const uint8_t *blob, unsigned len);
uint16_t g7_cfg_crc(const uint8_t *blob, unsigned len);   /* over [8, len) */
/* Compile profile idx of a validated blob.  Returns 0, or <0. */
int g7_cfg_compile(const uint8_t *blob, unsigned len, unsigned idx, g7_rprofile_t *out);
/* Macro table of a blob (pointers into it, so the blob must stay in place).
 * Fills all G7_MACROS entries (empty ones n = 0); returns the macro count
 * (0 before v3), or <0 for an invalid blob (then all are empty). */
int g7_cfg_macros(const uint8_t *blob, unsigned len, g7_rmacro_t out[G7_MACROS]);
/* Identity profile: L0 tap = same pad button, no shifts. */
void g7_rprofile_identity(g7_rprofile_t *p);

void g7_remap_init(g7_remap_t *r);            /* keeps r->prof and r->mac */
/* One tick: maps in -> out (out fully written).  Analog sticks pass through;
 * a trigger keeps its analog value only while its effective cell is the plain
 * identity "tap = PAD same trigger". */
void g7_remap_tick(g7_remap_t *r, uint32_t now_ms, const g7_input_t *in, g7_output_t *out);

#endif
