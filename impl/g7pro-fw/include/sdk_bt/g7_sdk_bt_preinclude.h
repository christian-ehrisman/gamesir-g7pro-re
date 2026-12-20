/* Per-unit preinclude for the G7 Pro Bluetooth Classic (EDR) SDK units.
 *
 * The fw-AC63_BT_SDK apps/hid board config enables both BLE and EDR.  Our
 * Stage-2 design is Classic BT composite HID only (no BLE stack, no BLE
 * advertising/LE host), so include the board config first (locking its
 * include guard and all other board settings) and then override only the
 * BT-related macros before app_config.h / the SDK config units derive
 * TCFG_* / profile-table shapes from them.
 */
#ifndef G7_SDK_BT_PREINCLUDE_H
#define G7_SDK_BT_PREINCLUDE_H

#include "board_config.h"

#undef TCFG_USER_BLE_ENABLE
#define TCFG_USER_BLE_ENABLE 0
#undef TCFG_USER_EDR_ENABLE
#define TCFG_USER_EDR_ENABLE 1
#undef USER_SUPPORT_PROFILE_HID
#define USER_SUPPORT_PROFILE_HID 1
#undef USER_SUPPORT_PROFILE_PNP
#define USER_SUPPORT_PROFILE_PNP 1

#endif /* G7_SDK_BT_PREINCLUDE_H */
