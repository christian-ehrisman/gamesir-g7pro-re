/* Link-time glue required by the prebuilt JieLi BR23 SDK bitcode archives
 * (fw-AC63_BT_SDK, Apache-2.0).
 *
 * The SDK archives are LLVM bitcode compiled with LTO; functions reference
 * configuration constants and log-tag symbols that the SDK's board/app
 * framework normally supplies. This file provides the minimal definitions for
 * our standalone firmware.
 *
 * ABI layouts/values mirror the SDK public headers:
 *   include_lib/system/syscfg_id.h     struct btif_item
 *   include_lib/system/task.h          struct task_info
 *   include_lib/driver/cpu/br23/asm/power_interface.h  struct low_power_param
 */
#include <stdint.h>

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
    { "sys_event", 7, 0, 256, 0 },
    { "btctrler", 4, 0, 512, 256 },
    { "btencry", 1, 0, 512, 128 },
    { "btstack", 3, 0, 768, 256 },
    { "systimer", 7, 0, 128, 0 },
    { 0, 0, 0, 0, 0 },
};

/* ---- LTO configuration constants ---- */
const int vm_max_size_config = 16 * 1024;
const int config_printf_time = 0;
const int config_asser = 0;
const int config_system_info = 0;
const int SDFILE_VFS_REDUCE_ENABLE = 0;
const int VIRFAT_FLASH_ENABLE = 0;
const int device_bulk_read_async_enable = 0;
const int sd0_sd1_use_the_same_hw = 0;
const int keep_card_at_active_status = 0;
const int sdx_can_operate_mmc_card = 0;
const int clock_sys_src_use_lrc_hw = 0;
const int support_vm_data_keep = 0;
const int config_update_mode = 0;

void cpu_assert_debug(void)
{
    for (;;) {
        __asm__ volatile("nop");
    }
}

/* Minimal board/power hooks expected by the SDK power/idle code. */
u8 is_pwm_led_on(void) { return 0u; }
u8 chg_reg_get(u8 addr) { (void)addr; return 0u; }
int eSystemConfirmStopStatus(void) { return 0; }

/* ---- Log tag constants (.LOG_TAG_CONST) ---- */
#define G7_LOG_TAG(tag)                                                       \
    const char log_tag_const_v_##tag                                          \
        __attribute__((section(".LOG_TAG_CONST"))) = 0;                       \
    const char log_tag_const_i_##tag                                          \
        __attribute__((section(".LOG_TAG_CONST"))) = 0;                       \
    const char log_tag_const_d_##tag                                          \
        __attribute__((section(".LOG_TAG_CONST"))) = 0;                       \
    const char log_tag_const_w_##tag                                          \
        __attribute__((section(".LOG_TAG_CONST"))) = 1;                       \
    const char log_tag_const_e_##tag                                          \
        __attribute__((section(".LOG_TAG_CONST"))) = 1;                       \
    const char log_tag_const_c_##tag                                          \
        __attribute__((section(".LOG_TAG_CONST"))) = 0

G7_LOG_TAG(HEAP_MEM);
G7_LOG_TAG(SYS_TMR);
G7_LOG_TAG(P_MEM);
G7_LOG_TAG(V_MEM);
G7_LOG_TAG(VM);
G7_LOG_TAG(SYSCFG);
G7_LOG_TAG(JLFS);
G7_LOG_TAG(PORT);
G7_LOG_TAG(KTASK);
G7_LOG_TAG(uECC);
G7_LOG_TAG(CLOCK);
G7_LOG_TAG(LP_TIMER);
G7_LOG_TAG(LRC);
G7_LOG_TAG(P33_MISC);
G7_LOG_TAG(P33);
G7_LOG_TAG(PMU);
G7_LOG_TAG(WKUP);
G7_LOG_TAG(SDFILE);
G7_LOG_TAG(CHARGE);
G7_LOG_TAG(DEBUG);
G7_LOG_TAG(PWM_LED);
G7_LOG_TAG(KEY);
G7_LOG_TAG(TMR);
G7_LOG_TAG(TRIM_VDD);
G7_LOG_TAG(CORE);
G7_LOG_TAG(CACHE);
G7_LOG_TAG(LP_KEY);
G7_LOG_TAG(USB);
G7_LOG_TAG(SD);
