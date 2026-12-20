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
#include "g7_boot.h"
#include "g7_bt.h"
#include "g7_eeprom.h"
#include "g7_engine.h"
#include "g7_hid.h"
#include "g7_input.h"
#include "g7_keys.h"
#include "g7_log.h"
#include "g7_usb.h"

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;

/* SDK runtime (fw-AC63_BT_SDK, Apache-2.0). */
extern void memory_init(void);
extern void log_early_init(int size);
extern void os_init(void);
extern void os_start(void);
extern void os_time_dly(int ticks);
extern unsigned long jiffies_msec(void);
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
extern u8 p33_rx_1byte(u16 addr);

/* Back to the MaskROM USB bootloader (4c4a:2342), as stock and the SDK's
 * go_mask_usb_updata(): boot state UPGRADE_USB_SOFT_KEY (2), then a soft
 * reset with PWR_CON bit 4. Runs from SRAM because the flash mapping is off
 * by the time hw_mmu_disable() returns. */
extern void local_irq_disable(void);
extern void ram_protect_close(void);
extern void hw_mmu_disable(void);
extern void nvram_set_boot_state(u32 state);

#define G7_P3_RST_SRC          0x0012u
#define G7_CLOCK_PWR_CON       (*(volatile u32 *)0x001e0000u)
#define G7_PWR_CON_RESET_BIT   (1u << 4)

#define G7_GUARD_MAGIC         0x67375001u
#define G7_GUARD_LIMIT         3u
#define G7_STABLE_SCANS        300u   /* ~3 s at the 10 ms scan tick */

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

/* ---- Crash-loop / combo safety nets (Stage-1 hardware bring-up) ----
 * g7_nv lives in .g7_noinit, a NOLOAD RAM range outside _bss_start.._bss_end:
 * the C runtime does not clear it across a watchdog/soft reset, while a
 * power cycle normally leaves random RAM that fails the magic check. Three
 * boots in a row that do not reach G7_STABLE_SCANS scans enter the UBOOT
 * bootloader instead of repeating a crash forever. */
struct g7_noinit {
    u32 magic;
    u32 run;
    u32 boots;
    u32 rst_src;
    u8 last[16];
    u8 early[8];
};

static volatile struct g7_noinit g7_nv __attribute__((section(".g7_noinit")));

/* Exported for diagnostics and the emulator smoke test. */
volatile u32 g7_boot_run;
volatile u32 g7_boot_count;
volatile u32 g7_boot_rst_src;
volatile u32 g7_guard_cleared;
volatile u32 g7_isp_reason;

static void g7_crumb(int n)
{
    g7_nv.last[g7_nv.boots & 15u] = (u8)n;
}

__attribute__((section(".volatile_ram_code"), noinline, used))
static void g7_enter_isp(void)
{
    local_irq_disable();
    ram_protect_close();
    hw_mmu_disable();
    nvram_set_boot_state(2u);
    G7_CLOCK_PWR_CON |= G7_PWR_CON_RESET_BIT;
    for (;;) {
        __asm__ volatile("nop");
    }
}

void g7_request_isp(uint32_t reason)
{
    g7_isp_reason = reason;
    g7_enter_isp();
}

static void g7_guard_boot(void)
{
    if (g7_nv.magic != G7_GUARD_MAGIC) {   /* power-on: RAM is random */
        g7_nv.magic = G7_GUARD_MAGIC;
        g7_nv.run = 0;
        g7_nv.boots = 0;
        g7_nv.rst_src = 0;
        for (unsigned i = 0; i < 16; i++) {
            g7_nv.last[i] = 0;
        }
        for (unsigned i = 0; i < 8; i++) {
            g7_nv.early[i] = 0;
        }
    }
    g7_nv.boots++;
    g7_nv.rst_src = p33_rx_1byte(G7_P3_RST_SRC);
    g7_boot_rst_src = g7_nv.rst_src;
    g7_boot_count = g7_nv.boots;
    g7_crumb(1);
    g7_nv.run++;
    g7_boot_run = g7_nv.run;
    if (g7_nv.run >= G7_GUARD_LIMIT) {
        g7_nv.run = 0;
        g7_boot_run = 0;
        g7_crumb(0xEE);
        g7_request_isp(G7_ISP_REASON_CRASH_LOOP);
    }
}

static void g7_guard_mark_stable(void)
{
    g7_nv.run = 0;
    g7_boot_run = 0;
    g7_guard_cleared = 1u;
    g7_crumb(8);
}

static void __attribute__((noinline)) g7_setup_arch(void)
{
    /* Guard first, before watchdog/clocks/voltages (as the C2/dongle
     * reference): a reset loop in later init then ends in the bootloader. */
    g7_guard_boot();

    memory_init();
    /* Stock startup initialises the SDK log mutex/pool before any SDK
     * log_print (sdfile/syscfg init emit log lines); without this the first
     * log_print in sdfile_init blocks forever on the zeroed mutex. */
    log_early_init(1024);
    g7_stack_magic_fill();
    wdt_close();
    port_init();

    /* Stock UBOOT combo: Home + Options held at power-up. */
    if (g7_board_isp_combo()) {
        g7_nv.run = 0;
        g7_boot_run = 0;
        g7_crumb(0xB0);
        g7_request_isp(G7_ISP_REASON_COMBO);
    }

    clk_init_osc_ldos(3u);
    clk_init_osc_cap(0x0au, 0x0au);
    clk_voltage_init(G7_CLOCK_MODE_ADAPTIVE, G7_SYSVDD_VOL_SEL_126V,
                     G7_PWR_LDO15, G7_VDC13_VOL_SEL_140V);
    /* FreeRTOS programs TTMR_PRD from clk_get("sys") once at scheduler start
     * and USB/BR23 BT share the 48 MHz PLL independent of the sys clock.
     * Standard HID boards boot at 24 MHz and never switch sys clock once the
     * tick timer and USB are live; do the same so BT runs at BT_NORMAL_HZ
     * from power-up without a runtime PLL switch (which would also slow the
     * 10 ms OS tick 4x and could kill the active USB CDC link). */
    clk_early_init(G7_SYS_CLOCK_INPUT_PLL_BT_OSC, 24000000u, 24000000u);
    g7_crumb(2);

    /* Match stock setup_arch order: tick/sys timers (sys_timer_init sets up
     * usr_timer_head list) before any usr_timer_add from power_init. */
    tick_timer_init();
    request_irq(G7_IRQ_EMUEXCPT_IDX, 2u, exception_irq_handler, 0u);
    request_irq(G7_IRQ_EXCEPTION_IDX, 2u, exception_irq_handler, 0u);
    sys_timer_init();
    (void)__crc16_mutex_init();
    power_init(&g7_power_param);
    g7_irq_global_enable();
    g7_crumb(4);
}

static g7_profile_t g_profile;

/* ---- Stage-2 engine + unified HID report state --------------------------- */
typedef struct {
    uint8_t id;   /* g7_keys.h logical ID 1..32 */
    uint8_t btn;  /* g7_input.h G7_BTN_* index */
} g7_id_btn_t;

static const g7_id_btn_t g7_id_btn_map[] = {
    { G7_ID_DPAD_UP,    G7_BTN_DPAD_UP },
    { G7_ID_DPAD_DOWN,  G7_BTN_DPAD_DOWN },
    { G7_ID_DPAD_LEFT,  G7_BTN_DPAD_LEFT },
    { G7_ID_DPAD_RIGHT, G7_BTN_DPAD_RIGHT },
    { G7_ID_L1,         G7_BTN_LB },
    { G7_ID_R1,         G7_BTN_RB },
    { G7_ID_L3,         G7_BTN_LS },
    { G7_ID_R3,         G7_BTN_RS },
    { G7_ID_A,          G7_BTN_A },
    { G7_ID_B,          G7_BTN_B },
    { G7_ID_X,          G7_BTN_X },
    { G7_ID_Y,          G7_BTN_Y },
    { G7_ID_HOME,       G7_BTN_HOME },
    { G7_ID_VIEW,       G7_BTN_VIEW },
    { G7_ID_MENU,       G7_BTN_MENU },
    { G7_ID_16,         G7_BTN_SHARE },
    { G7_ID_17,         G7_BTN_L4 },
    { G7_ID_18,         G7_BTN_R4 },
    { G7_ID_31,         G7_BTN_L5 },
    { G7_ID_32,         G7_BTN_R5 },
};

#define G7_RPT_COUNT     4u
#define G7_RPT_BUF_MAX   G7_HID_KEYBOARD_RPT_LEN /* 13: largest unified report */
#define G7_BT_TEST_MS    200u

static g7_engine_t g_engine;
static g7_input_t g_engine_in;
static g7_output_t g_engine_out;
static uint8_t g_rpt_buf[G7_RPT_COUNT][G7_RPT_BUF_MAX];
static uint8_t g_rpt_last[G7_RPT_COUNT][G7_RPT_BUF_MAX];
static uint8_t g_rpt_sent[G7_RPT_COUNT];
static uint32_t g_test_start_ms;
static uint32_t g_test_rid;
static uint8_t g_test_active;

static const uint8_t g_rpt_rid[G7_RPT_COUNT] = {
    G7_HID_RID_GAMEPAD, G7_HID_RID_CONSUMER,
    G7_HID_RID_KEYBOARD, G7_HID_RID_MOUSE
};
static const uint8_t g_rpt_len[G7_RPT_COUNT] = {
    G7_HID_GAMEPAD_RPT_LEN, G7_HID_CONSUMER_RPT_LEN,
    G7_HID_KEYBOARD_RPT_LEN, G7_HID_MOUSE_RPT_LEN
};

static void g7_logical_to_input(uint32_t logical, g7_input_t *in)
{
    uint32_t buttons = 0u;
    for (unsigned i = 0; i < sizeof(g7_id_btn_map) / sizeof(g7_id_btn_map[0]); i++) {
        if ((logical & G7_ID_BIT(g7_id_btn_map[i].id)) != 0u) {
            buttons |= G7_BIT(g7_id_btn_map[i].btn);
        }
    }
    in->buttons = buttons;
    in->lx = 0;
    in->ly = 0;
    in->rx = 0;
    in->ry = 0;
    in->lt = ((logical & G7_ID_BIT(G7_ID_TRIGGER1)) != 0u) ? 255u : 0u;
    in->rt = ((logical & G7_ID_BIT(G7_ID_TRIGGER2)) != 0u) ? 255u : 0u;
}

static void g7_encode_report(uint32_t idx, const g7_output_t *out, uint8_t *buf)
{
    if (idx == 0u) {
        g7_hid_gamepad_report(out, buf);
    } else if (idx == 1u) {
        g7_hid_consumer_report(out, buf);
    } else if (idx == 2u) {
        g7_hid_keyboard_report(out, buf);
    } else {
        g7_hid_mouse_report(out, buf);
    }
}

static int g7_buf_equal(const uint8_t *a, const uint8_t *b, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        if (a[i] != b[i]) {
            return 0;
        }
    }
    return 1;
}

static void g7_buf_copy(uint8_t *dst, const uint8_t *src, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        dst[i] = src[i];
    }
}

/* `hidtest <rid>` console hook: ~200 ms synthetic input for one report. */
static void g7_apply_test_override(uint32_t now_ms)
{
    if (g7_bt_test_req != 0u && g7_bt_connected()) {
        g_test_rid = g7_bt_test_req;
        g7_bt_test_req = 0u;
        g_test_start_ms = now_ms;
        g_test_active = 1u;
    }
    if (!g_test_active) {
        return;
    }
    if ((uint32_t)(now_ms - g_test_start_ms) >= G7_BT_TEST_MS) {
        g_test_active = 0u;
        return;
    }
    switch (g_test_rid) {
    case G7_HID_RID_GAMEPAD:
        g_engine_out.gamepad_buttons |= G7_BIT(G7_BTN_A);
        break;
    case G7_HID_RID_CONSUMER:
        g_engine_out.consumer[0] = 0x00CDu;
        g_engine_out.consumer[1] = 0u;
        g_engine_out.consumer_count = 1u;
        break;
    case G7_HID_RID_KEYBOARD:
        g_engine_out.kbd_keys[0] = 0x04u;
        g_engine_out.kbd_key_count = 1u;
        break;
    case G7_HID_RID_MOUSE:
        g_engine_out.mouse_dx = 20;
        break;
    default:
        break;
    }
}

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
    g7_crumb(3);
    g7_profile_default(&g_profile);
    g7_engine_init(&g_engine, G7_ENGINE_TAPPING_MS);
    g7_engine_load_profile(&g_engine, 0, &g_profile);
    g7_key_debounce_init(&key_db);
    g7_board_pled_set(1);
    g7_pled_state = 1u;
    /* Read-only 24C64 probe + stock sensor record at 0x1840.  Bounded waits
     * make this a quick no-op when no EEPROM answers on the bus. */
    g7_eeprom_boot_read();
    /* Stage-1 diagnostics: CDC-only USB log device, then the log task.  The
     * log task never touches USB registers until the host opens the port. */
    (void)g7_usb_start();
    g7_log_init();
    g7_log("g7pro Stage-1 bring-up");
    g7_log("boot: rst_src=0x%x boots=%u run=%u",
           (unsigned)g7_boot_rst_src, (unsigned)g7_boot_count,
           (unsigned)g7_boot_run);
    g7_log("guard: magic=0x%x cleared=%u",
           (unsigned)g7_nv.magic, (unsigned)g7_guard_cleared);
    g7_log("eeprom: status=%u init_rc=%u present=%u timeouts=%u",
           (unsigned)g7_eeprom_status, (unsigned)g7_eeprom_init_rc,
           (unsigned)g7_eeprom_present, (unsigned)g7_iic_timeouts);
    g7_log("eeprom: sensor=%02x %02x %02x sentinel=%u",
           (unsigned)g7_eeprom_sensor[0], (unsigned)g7_eeprom_sensor[1],
           (unsigned)g7_eeprom_sensor[2],
           (unsigned)g7_eeprom_sensor_sentinel);
    g7_log("usb: started=%u rc=%d open=%d",
           (unsigned)g7_usb_started, (int)g7_usb_rc, g7_usb_port_open());
    {
        int bt_rc = g7_bt_start();
        g7_log("bt: start rc=%d", bt_rc);
    }
    static uint32_t prev_k1 = 0xFFFFFFFFu;
    static uint32_t combo_scans;
    uint32_t prev_k2 = 0xFFFFFFFFu;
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
        /* Runtime UBOOT safety net: holding Home+Options (the stock update
         * combo) for ~300 ms enters the bootloader even if it was missed at
         * power-on.  Normal boot still passes the early g7_board_isp_combo(). */
        if ((k1 & 0x140000u) == 0x140000u) {
            if (++combo_scans >= 30u) {
                g7_nv.run = 0;
                g7_boot_run = 0;
                g7_crumb(0xB0);
                g7_request_isp(G7_ISP_REASON_COMBO);
            }
        } else {
            combo_scans = 0u;
        }
        if (changed != 0u || k1 != prev_k1 || k2 != prev_k2) {
            g7_log("keys: raw1=%08x raw2=%x changed=%08x",
                   (unsigned)k1, (unsigned)k2, (unsigned)changed);
            g7_log("keys: accepted=%08x logical=%08x",
                   (unsigned)key_db.accepted, (unsigned)g7_key1_logical);
            prev_k1 = k1;
            prev_k2 = k2;
        }
        if (!g7_guard_cleared && g7_key_scan_count >= G7_STABLE_SCANS) {
            g7_guard_mark_stable();
            g7_log("guard: stable after %u scans", (unsigned)g7_key_scan_count);
        }

        /* Stage-2: map accepted logical keys through the stateful engine and
         * emit changed unified HID reports over Classic BT. */
        uint32_t now_ms = (uint32_t)jiffies_msec();
        g7_logical_to_input(g7_key1_logical, &g_engine_in);
        g7_engine_tick(&g_engine, now_ms, &g_engine_in, &g_engine_out);
        g7_apply_test_override(now_ms);
        g7_bt_poll(now_ms);
        if (!g7_bt_connected()) {
            for (unsigned i = 0; i < G7_RPT_COUNT; i++) {
                g_rpt_sent[i] = 0u;
            }
        } else if (!g7_bt_busy()) {
            for (unsigned i = 0; i < G7_RPT_COUNT; i++) {
                if (g7_bt_busy()) {
                    break;
                }
                uint32_t len = g_rpt_len[i];
                g7_encode_report(i, &g_engine_out, g_rpt_buf[i]);
                if (g_rpt_sent[i] &&
                    g7_buf_equal(g_rpt_buf[i], g_rpt_last[i], len)) {
                    continue;
                }
                int rc = g7_bt_send(g_rpt_rid[i], &g_rpt_buf[i][1],
                                    (uint16_t)(len - 1u));
                if (rc == 0) {
                    g7_buf_copy(g_rpt_last[i], g_rpt_buf[i], len);
                    g_rpt_sent[i] = 1u;
                } else {
                    break;
                }
            }
        }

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
