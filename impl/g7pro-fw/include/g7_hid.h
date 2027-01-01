#ifndef G7_HID_H
#define G7_HID_H

#include <stddef.h>
#include <stdint.h>
#include "g7_input.h"

/* HID report descriptors and report encoders.
 *
 * Legacy stock v2.55 descriptors (kept for reference and comparison, see
 * notes/07-stock-firmware-re-map.md §4.9):
 *   - plain gamepad: 78 B, no report ID, 10-byte input report
 *     (17 buttons + hat + six 8-bit axes)
 *   - composite: 214 B, report IDs 3 (keyboard), 2 (consumer), 9 (mouse),
 *     16/18 (vendor in), 15 (vendor out)
 * Unified Stage-2 descriptor: 247 B, one top-level report per collection:
 *   0x01 gamepad (10-byte payload), 0x03 keyboard (12 B), 0x02 consumer
 *   (4 B), 0x09 mouse (7 B), all without the unused vendor block.
 * Bluetooth descriptor: 253 B, an empty GamePad collection (no report)
 * followed by the unified descriptor, so macOS publishes PrimaryUsage 1/5 and
 * SDL (Moonlight) lists the controller, while the mouse elements still come
 * before the real gamepad's.  Its consumer usages are 0x6F..0xEA only (SDL
 * counts each as a button and wraps button numbers above 255).  Must stay <= 255 B (one-byte
 * SDP length in the SDK).  The receiver keeps the unified descriptor.
 * Keep the report encoders in sync with the unified descriptor (host tests
 * assert the sizes). */

#define G7_HID_DESC_GAMEPAD_LEN    78u
#define G7_HID_DESC_COMPOSITE_LEN  214u
#define G7_HID_DESC_UNIFIED_LEN    247u
#define G7_HID_DESC_BT_PREFIX_LEN  7u
/* prefix + unified with a 1 B shorter consumer collection (g7_hid.c) */
#define G7_HID_DESC_BT_LEN         (G7_HID_DESC_BT_PREFIX_LEN + G7_HID_DESC_UNIFIED_LEN - 1u)

extern const uint8_t g7_hid_desc_gamepad[G7_HID_DESC_GAMEPAD_LEN];
extern const uint8_t g7_hid_desc_composite[G7_HID_DESC_COMPOSITE_LEN];
extern const uint8_t g7_hid_desc_unified[G7_HID_DESC_UNIFIED_LEN];
extern const uint8_t g7_hid_desc_bt[G7_HID_DESC_BT_LEN];

/* Bluetooth descriptor for the `bt id vizier` identity (notes/29): one
 * GamePad collection, RID 1, laid out for macOS's SteelSeries Vizier
 * personality (buttons 1..16 in Vizier order, hat, Share as Consumer 0xB2,
 * X Y Z Rz sticks, Simulation Brake/Accelerator triggers).  Gamepad only:
 * with a known game-controller ID macOS binds AppleGCHIDUserEventDriver,
 * which drops keyboard and pointer reports anyway (2026-12-31). */
#define G7_HID_DESC_BT_XB_LEN      110u
extern const uint8_t g7_hid_desc_bt_xb[G7_HID_DESC_BT_XB_LEN];

/* HID class descriptors (bDescriptorType 0x21), report lengths patched. */
#define G7_HID_CLASS_DESC_LEN      9u
extern const uint8_t g7_hid_class_desc_gamepad[G7_HID_CLASS_DESC_LEN];
extern const uint8_t g7_hid_class_desc_composite[G7_HID_CLASS_DESC_LEN];
extern const uint8_t g7_hid_class_desc_unified[G7_HID_CLASS_DESC_LEN];

/* Report IDs used in the unified/composite descriptors. */
#define G7_HID_RID_GAMEPAD   1u
#define G7_HID_RID_KEYBOARD  3u
#define G7_HID_RID_CONSUMER  2u
#define G7_HID_RID_MOUSE     9u
#define G7_HID_RID_VENDOR_IN1 16u
#define G7_HID_RID_VENDOR_IN2 18u
#define G7_HID_RID_VENDOR_OUT 15u

/* Total report sizes including the report-ID byte where applicable. */
#define G7_HID_GAMEPAD_PAYLOAD_LEN 10u
#define G7_HID_GAMEPAD_RPT_LEN   11u  /* RID + 10-byte gamepad payload */
#define G7_HID_KEYBOARD_RPT_LEN  13u  /* RID + mod + reserved + 10 keys */
#define G7_HID_CONSUMER_RPT_LEN  5u   /* RID + two u16 usages */
#define G7_HID_MOUSE_RPT_LEN     8u   /* RID + buttons + dx + dy + wheel + pad */

/* HID gamepad button bit numbers (usage 1..17) used by the encoder. */
#define G7_HID_BTN_A       1u
#define G7_HID_BTN_B       2u
#define G7_HID_BTN_X       3u
#define G7_HID_BTN_Y       4u
#define G7_HID_BTN_LB      5u
#define G7_HID_BTN_RB      6u
#define G7_HID_BTN_VIEW    7u
#define G7_HID_BTN_MENU    8u
#define G7_HID_BTN_LS      9u
#define G7_HID_BTN_RS      10u
#define G7_HID_BTN_HOME    11u
#define G7_HID_BTN_SHARE   12u
#define G7_HID_BTN_L4      13u
#define G7_HID_BTN_R4      14u
#define G7_HID_BTN_L5      15u
#define G7_HID_BTN_R5      16u
#define G7_HID_BTN_M       17u
#define G7_HID_BTN_COUNT   17u

/* Unified gamepad report (11 bytes): RID 0x01 then the 10-byte gamepad
 * payload. Axes are -2048..2047 mapped to 1..255 centered at 128; Y axes
 * are inverted to HID direction. Byte order: X=lx, Y=ly, Z=lt, Rz=rt,
 * Rx=rx, Ry=ry. */
void g7_hid_gamepad_report(const g7_output_t *out, uint8_t buf[G7_HID_GAMEPAD_RPT_LEN]);

/* Same 11 bytes for g7_hid_desc_bt_xb: buttons (A B R4 X Y R5 LB RB L4 L5
 * View Menu Home LS RS M = usages 1..16), hat in the low nibble of buf[3]
 * with Share at bit 4, then X=lx Y=ly Z=rx Rz=ry, Brake=lt, Accelerator=rt,
 * one zero pad byte. */
void g7_hid_gamepad_report_xb(const g7_output_t *out, uint8_t buf[G7_HID_GAMEPAD_RPT_LEN]);

/* Composite reports (each includes its report ID in buf[0]). */
void g7_hid_keyboard_report(const g7_output_t *out, uint8_t buf[G7_HID_KEYBOARD_RPT_LEN]);
void g7_hid_consumer_report(const g7_output_t *out, uint8_t buf[G7_HID_CONSUMER_RPT_LEN]);
void g7_hid_mouse_report(const g7_output_t *out, uint8_t buf[G7_HID_MOUSE_RPT_LEN]);

#endif /* G7_HID_H */
