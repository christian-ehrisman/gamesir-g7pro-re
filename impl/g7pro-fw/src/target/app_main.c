/* GameSir G7 Pro / BR23 target bring-up using the JieLi SDK runtime.
 *
 * This is the first SDK-backed boot stage: it initializes the RTOS, clocks,
 * power and system timer, creates the app_core task and enters the scheduler.
 * Board peripherals from include/g7_board.h are added incrementally after
 * hardware verification.
 */
#include <stdint.h>
#include <stddef.h>
#include "g7_board.h"
#include "g7_input.h"
#include "g7_keys.h"

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;

/* SDK runtime (fw-AC63_BT_SDK, Apache-2.0). */
extern void memory_init(void);
extern void os_init(void);
extern void os_start(void);
extern void os_time_dly(int ticks);
/* Prebuilt system.a task_create takes (task, p, name) and looks up the
 * priority/stack/qsize in task_info_table by name (task.h prototype). */
extern int task_create(void (*task)(void *p), void *p, const char *name);
extern void wdt_close(void);
extern void port_init(void);
extern void tick_timer_init(void);
extern void sys_timer_init(void);
extern int __crc16_mutex_init(void);
extern int clk_early_init(u8 sys_in, u32 input_freq, u32 out_freq);
extern void clk_init_osc_ldos(u8 ldos);
extern void clk_init_osc_cap(u8 sel_l, u8 sel_r);
extern void clk_voltage_init(u8 mode, u8 sys_dvdd, u8 pwr_mode, u8 vdc13);
extern void power_init(const void *param);
extern void request_irq(u8 index, u8 priority, void (*handler)(void), u8 cpu_id);

/* BR23 clock/power constants (asm/clock.h, asm/power/p33.h, power_interface.h). */
#define G7_CLOCK_MODE_ADAPTIVE      0u
#define G7_SYSVDD_VOL_SEL_126V      14u
#define G7_VDC13_VOL_SEL_140V       7u
#define G7_PWR_LDO15                2u
#define G7_SYS_CLOCK_INPUT_PLL_BT_OSC 7u
#define G7_OSC_TYPE_BT_OSC          2u
#define G7_VDDIOM_VOL_30V           4u
#define G7_VDDIOW_VOL_28V           2u

#define G7_IRQ_EMUEXCPT_IDX         0u
#define G7_IRQ_EXCEPTION_IDX        1u

/* ABI-compatible copy of SDK struct low_power_param (power_interface.h). */
struct g7_low_power_param {
    u8 osc_type;
    u32 btosc_hz;
    u8 delay_us;
    u8 config;
    u8 btosc_disable;
    u8 dcdc_port;
    u8 vddiom_lev;
    u8 vddiow_lev;
    u8 pd_wdvdd_lev;
    u8 vddio_keep;
    u8 vdc13_keep;
    u32 osc_delay_us;
    u16 dcdc_delay_us;
    u8 virtual_rtc;
    u32 vir_rtc_trim_time;
    u8 user_nv_timer_en;
    u16 nv_timer_interval;
    u8 rtc_clk;
    u8 lvd_keep;
};

/* Board defaults are provisional until measured against stock v2.55 on the
 * unit (voltage levels follow the SDK BR23 HID demo defaults). */
static const struct g7_low_power_param g7_power_param = {
    .osc_type      = G7_OSC_TYPE_BT_OSC,
    .btosc_hz      = 24000000u,
    .delay_us      = 96u,
    .config        = 0u, /* stay out of powerdown while USB/BT run */
    .btosc_disable = 0u,
    .vddiom_lev    = G7_VDDIOM_VOL_30V,
    .vddiow_lev    = G7_VDDIOW_VOL_28V,
};

u32 stack_magic[4]  __attribute__((section(".stack_magic"), used));
u32 stack_magic0[4] __attribute__((section(".stack_magic0"), used));

static void g7_stack_magic_fill(void)
{
    for (unsigned i = 0; i < 4; i++) {
        stack_magic[i] = 0x5a5a5a5au;
        stack_magic0[i] = 0x5a5a5a5au;
    }
}

__attribute__((interrupt("")))
void exception_irq_handler(void)
{
    for (;;) {
        __asm__ volatile("nop");
    }
}

/* Open both global interrupt gates and clear the priority mask.
 * icfg bit 9 is the sti/cli enable, bit 8 the second gate the hardware
 * clears on IRQ entry (and restores on rti); cpu_irq_disabled() treats
 * (icfg & 0x300) != 0x300 and IPMASK == 6 as disabled. */
static void g7_irq_global_enable(void)
{
    u32 cfg;
    __asm__ volatile("cli" ::: "memory");
    *(volatile u32 *)0x0010f1a8u = 0u; /* q32DSP(0)->IPMASK */
    __asm__ volatile("%0 = icfg" : "=r"(cfg) :: "memory");
    cfg |= 0x300u;
    __asm__ volatile("icfg = %0" :: "r"(cfg) : "memory");
    __asm__ volatile("csync" ::: "memory");
    __asm__ volatile("sti" ::: "memory");
}

static void g7_setup_arch(void)
{
    memory_init();
    g7_stack_magic_fill();
    wdt_close();
    port_init();

    clk_init_osc_ldos(3u);
    clk_init_osc_cap(0x0au, 0x0au);
    clk_voltage_init(G7_CLOCK_MODE_ADAPTIVE, G7_SYSVDD_VOL_SEL_126V,
                     G7_PWR_LDO15, G7_VDC13_VOL_SEL_140V);
    clk_early_init(G7_SYS_CLOCK_INPUT_PLL_BT_OSC, 24000000u, 96000000u);

    /* Match stock setup_arch order: tick/sys timers (sys_timer_init sets up
     * usr_timer_head list) before any usr_timer_add from power_init. */
    tick_timer_init();
    request_irq(G7_IRQ_EMUEXCPT_IDX, 2u, exception_irq_handler, 0u);
    request_irq(G7_IRQ_EXCEPTION_IDX, 2u, exception_irq_handler, 0u);
    sys_timer_init();
    (void)__crc16_mutex_init();
    power_init(&g7_power_param);
    g7_irq_global_enable();
}

static g7_profile_t g_profile;

/* Key-scan state exported for emulator memory dumps / diagnostics. */
volatile uint32_t g7_key1_raw;
volatile uint32_t g7_key2_raw;
volatile uint32_t g7_key1_changed;
volatile uint32_t g7_key1_logical;
volatile uint32_t g7_key_scan_count;
volatile uint32_t g7_pled_state;

static void g7_app_core_task(void *arg)
{
    g7_key_debounce_t key_db;

    (void)arg;
    g7_board_init();
    g7_profile_default(&g_profile);
    g7_key_debounce_init(&key_db);
    g7_board_pled_set(1);
    g7_pled_state = 1u;
    for (;;) {
        uint32_t k1 = 0u;
        uint32_t k2 = 0u;
        uint32_t changed;

        g7_board_key_scan(&k1, &k2);
        g7_key1_raw = k1;
        g7_key2_raw = k2;
        changed = g7_key_debounce_step(&key_db, k1);
        g7_key1_changed = changed;
        g7_key1_logical = g7_keys_logical_mask(key_db.accepted);
        g7_key_scan_count++;

        /* ~1 Hz PLED heartbeat: scan runs once per 10 ms OS tick. */
        if ((g7_key_scan_count % 100u) == 0u) {
            uint32_t on = (g7_pled_state != 0u) ? 0u : 1u;
            g7_pled_state = on;
            g7_board_pled_set((int)on);
        }
        os_time_dly(1);
    }
}

int main(void)
{
    wdt_close();
    os_init();
    g7_setup_arch();
    task_create(g7_app_core_task, NULL, "app_core");
    os_start();
    for (;;) {
        __asm__ volatile("idle");
    }
    return 0;
}
