/* Per-unit preinclude for the G7 Pro USB CDC SDK units.
 *
 * The fw-AC63_BT_SDK apps/hid board config forces the USB PC module off
 * (TCFG_PC_ENABLE=0) and selects a speaker/mic/HID class mask.  Our Stage-1
 * debug log is a CDC ACM class device, so include the board config first
 * (locking its include guard and all other board settings) and then override
 * only the USB-related macros before app_config.h / usb_common_def.h derive
 * TCFG_USB_SLAVE_* from them.
 */
#ifndef G7_SDK_USB_PREINCLUDE_H
#define G7_SDK_USB_PREINCLUDE_H

#include "sdk_bt/g7_sdk_bt_preinclude.h"

#undef TCFG_PC_ENABLE
#define TCFG_PC_ENABLE 1
#undef TCFG_APP_PC_EN
#define TCFG_APP_PC_EN TCFG_PC_ENABLE

/* CDC_CLASS (0x10) lives in usb_common_def.h, which we include right after
 * this mask is set; use the literal so the include order is well-defined. */
#undef USB_DEVICE_CLASS_CONFIG
#define USB_DEVICE_CLASS_CONFIG (0x10u)

/* No OTG/role detection in Stage 1: the app task calls usb_device_mode(0,
 * CDC_CLASS) directly, as c2-open-firmware's USB_PC_NO_APP_MODE path does. */
#undef TCFG_OTG_USB_DEV_EN
#define TCFG_OTG_USB_DEV_EN 0

#include "usb_common_def.h"
#include "usb_std_class_def.h"

/* app-level efuse hook called by the SDK usb user_setup.c; provided by
 * src/target/sdk_stubs.c (returns 0 = host-type check disabled). */
int efuse_get_host_type_check_en(void);

#endif /* G7_SDK_USB_PREINCLUDE_H */
