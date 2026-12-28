/* Link-time glue required by the prebuilt JieLi BR23 SDK bitcode archives
 * (fw-AC63_BT_SDK, Apache-2.0).
 *
 * The SDK archives are LLVM bitcode compiled with LTO; functions reference
 * configuration constants, log tags and board tables that the SDK's
 * board/app framework normally supplies.  The configuration constants and
 * log-tag symbols now come from the real SDK config units in apps/hid/config
 * (compiled by the Makefile), so this file only contains the G7 Pro-specific
 * tables and hooks that no SDK config unit defines.
 *
 * ABI layouts/values mirror the SDK public headers:
 *   include_lib/system/syscfg_id.h     struct btif_item
 *   include_lib/system/task.h          struct task_info
 */
#include <stdint.h>

#include "g7_boot.h"
#include "g7_bt.h"

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;

/* ---- Flash/BTIF config table (syscfg_id.h) ---- */
struct g7_btif_item {
    u16 id;
    u16 data_len;
};

const struct g7_btif_item btif_table[] = {
    { 102, 6 },   /* CFG_BT_MAC_ADDR */
    { 110, 6 },   /* CFG_BT_FRE_OFFSET */
    { 0,   0 },   /* terminator */
};

/* ---- RTOS task table (system/task.h) ---- */
struct g7_task_info {
    const char *name;
    u8 prio;
    u8 core;
    u16 stack_size;
    u16 qsize;
};

const struct g7_task_info task_info_table[] = {
    { "app_core", 1, 0, 1024, 128 },
    { "sys_event", 7, 0, 512, 0 },
    { "btctrler", 4, 0, 512, 256 },
    { "btencry", 1, 0, 512, 128 },
    { "btstack", 3, 0, 768, 256 },
    { "systimer", 7, 0, 128, 0 },
    { "update", 1, 0, 512, 0 },
    { 0, 0, 0, 0, 0 },
};

/* LTO configuration constants not defined by apps/hid/config units.  The
 * rest (config_update_mode, keep_card_at_active_status, log tags, ...) come
 * from the real SDK config objects. */
const int vm_max_size_config = 16 * 1024;
const int VIRFAT_FLASH_ENABLE = 0;

void cpu_assert_debug(void)
{
    u32 reti, rete, rets;
    __asm__ volatile("%0 = reti" : "=r"(reti) :: "memory");
    __asm__ volatile("%0 = rete" : "=r"(rete) :: "memory");
    __asm__ volatile("%0 = rets" : "=r"(rets) :: "memory");
    g7_crash_reset(G7_CRASH_KIND_ASSERT, reti, rete, rets);
}

/* Minimal board/power hooks expected by the SDK power/idle code. */
u8 is_pwm_led_on(void) { return 0u; }
u8 chg_reg_get(u8 addr) { (void)addr; return 0u; }
int eSystemConfirmStopStatus(void) { return 0; }
