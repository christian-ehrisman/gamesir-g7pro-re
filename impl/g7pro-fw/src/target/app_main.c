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
#include "g7_lq.h"
#include "g7_bt.h"
#include "g7_eeprom.h"
#include "g7_engine.h"
#include "g7_hid.h"
#include "g7_input.h"
#include "g7_keys.h"
#include "g7_trig_target.h"
#include "g7_stick_target.h"
#include "g7_led_target.h"
#include "g7_power_target.h"
#include "g7_rumble_target.h"
#include "g7_led.h"
#include "g7_cfg_target.h"
#include "g7_imu_target.h"
#include "g7_log.h"
#include "g7_usb.h"
#include "g7_adc.h"
#include "g7_hostsel.h"
#include "g7_mode.h"

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;

/* SDK runtime (fw-AC63_BT_SDK, Apache-2.0). */
extern void memory_init(void);
extern void os_init(void);
extern void os_start(void);
extern void os_time_dly(int ticks);
extern unsigned long jiffies_msec(void);
/* Prebuilt system.a task_create takes (task, p, name) and looks up the
 * priority/stack/qsize in task_info_table by name (task.h prototype). */
extern int task_create(void (*task)(void *p), void *p, const char *name);
extern void wdt_close(void);
extern void wdt_init(u8 time);
extern void wdt_clear(void);
#define WDT_4S 0x0Cu /* asm/wdt.h */
extern void port_init(void);
extern void tick_timer_init(void);
extern void sys_timer_init(void);
extern int __crc16_mutex_init(void);
extern int clk_early_init(u8 sys_in, u32 input_freq, u32 out_freq);
void g7_clk_log(void);
extern void clk_init_osc_ldos(u8 ldos);
extern void clk_init_osc_cap(u8 sel_l, u8 sel_r);
extern void clk_voltage_init(u8 mode, u8 sys_dvdd, u8 pwr_mode, u8 vdc13);
extern void power_init(const void *param);
extern void request_irq(u8 index, u8 priority, void (*handler)(void), u8 cpu_id);
extern u8 p33_rx_1byte(u16 addr);
extern void p33_tx_1byte(u16 addr, u8 data0);

/* Back to the MaskROM USB bootloader (4c4a:2342), as stock and the SDK's
 * go_mask_usb_updata(): boot state UPGRADE_USB_SOFT_KEY (2), then a soft
 * reset with PWR_CON bit 4. Runs from SRAM because the flash mapping is off
 * by the time hw_mmu_disable() returns. */
extern void local_irq_disable(void);
extern void ram_protect_close(void);
extern void hw_mmu_disable(void);
extern void nvram_set_boot_state(u32 state);

#define G7_P3_RST_SRC          0x0012u
#define G7_P3_ANA_LAT          0x00afu   /* pad/analog latch (asm/power/p33.h) */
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
    u32 reti, rete, rets;
    /* Capture the interrupted PC/return state before any C call (which
     * overwrites rets).  Record it outside .bss and reset: never spin here
     * with D+ up, or the host only sees an ACKed SETUP and no EP0 IN. */
    __asm__ volatile("%0 = reti" : "=r"(reti) :: "memory");
    __asm__ volatile("%0 = rete" : "=r"(rete) :: "memory");
    __asm__ volatile("%0 = rets" : "=r"(rets) :: "memory");
    g7_crash_reset(G7_CRASH_KIND_IRQ, reti, rete, rets);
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
    /* Crash breadcrumbs from exception_irq_handler / cpu_assert_debug. */
    u32 crash_magic;
    u32 crash_count;
    u32 crash_kind;
    u32 crash_reti;
    u32 crash_rete;
    u32 crash_rets;
    u32 crash_bt_step;
    /* btstart breadcrumbs (G7_BTMARK_*); valid when bt_magic matches. */
    u32 bt_magic;
    u32 bt_bits;
    u32 bt_last_bit;
    u32 bt_last_val;
    u32 bt_seq;
    char bt_task[12];
    u32 bt_ring_bit[16];
    u32 bt_ring_val[16];
    /* BT autostart policy (appended; read/written only by app_core). */
    u32 bt_crash_base;   /* crash_count when BT was armed this boot */
    u32 bt_auto_off;     /* == G7_BTAUTO_OFF_MAGIC: autostart disabled */
    /* Operating mode (appended): restart reason and `pwr sw` simulation. */
    u32 mode_restart;    /* == G7_MODE_RESTART_MAGIC: restarted for a switch move */
    u32 sw_sim_magic;    /* == G7_SW_SIM_MAGIC: simulated switch position */
    u32 sw_sim_raw;      /* ADC value fed instead of the switch */
    u32 sw_sim_real;     /* real position when it was set */
    u32 sw_sim_boots;    /* restarts left */
    /* Bluetooth identity for the next BT start (appended; CDC `bt id`). */
    u32 bt_id_magic;     /* == G7_BTID_MAGIC: bt_id is valid */
    u32 bt_id;           /* index into g7_bt_idents (g7_bt.c), 0 = GameSir */
};

/* Snapshot of the previous boot's btmark state, taken in g7_guard_boot()
 * before any task_create can add marks, then printed by the app task. */
static struct {
    u32 valid, bits, seq;
    u32 ring_bit[16];
    u32 ring_val[16];
    char task[12];
} g7_btsnap;

#define G7_BTMARK_MAGIC 0x6737424du /* "G7BM" */

#define G7_CRASH_MAGIC 0x67374352u /* "G7CR" */
#define G7_BTAUTO_OFF_MAGIC 0x6737414Fu /* "G7AO" */
#define G7_RST_SRC_WDT      0x4u        /* measured: wdtest irq|block */

static volatile struct g7_noinit g7_nv __attribute__((section(".g7_noinit")));

/* Exported for diagnostics and the emulator smoke test. */
volatile u32 g7_boot_run;
volatile u32 g7_boot_count;
volatile u32 g7_boot_rst_src;
volatile u32 g7_guard_cleared;
volatile u32 g7_isp_reason;
volatile u32 g7_bt_start_req;
volatile u32 g7_bt_started;
volatile u32 g7_wdtest;   /* 1 = spin IRQs-off, 2 = block w/o kicking */
volatile u32 g7_bt_auto_skip;  /* why autostart was skipped (0 = not) */

/* Operating mode from the rear switch (g7_mode.h, notes/24), as stock v2.55:
 * a settled move into or out of the middle is a clean restart (BT
 * disconnected first), and one decision at guard-stable picks WIRED (middle:
 * USB only, the radio never runs), CHARGE (side position, plugged in, not
 * started by Home: radio off, ring dark, Home connects) or WIRELESS.
 * Unplugged in WIRED/CHARGE is off (power policy G7_PWR_OFF_WIRED). */
extern void p33_soft_reset(void);
extern g7_modesw_t g7_sw;
extern volatile u32 g7_power_boot_wkup;
volatile u32 g7_mode;           /* G7_MODE_*, decided at guard-stable */
volatile u32 g7_bt_wired_hold;  /* radio held (WIRED / CHARGE) */
static u8 g7_sw_acted = G7_SW_UNKNOWN;   /* position the mode is for */
static u32 g7_sw_moved_t;       /* last accepted switch change */
static u8 g7_restart_stage;     /* 1 disconnecting, 2 settling, then restart */
static u32 g7_restart_t0, g7_restart_resend_t;
static volatile u8 g7_home_sim;  /* `pwr home`: a Home press for the mode logic */
int g7_bt_auto_enabled(void);
#define G7_SW_ADC_CH    0xAu      /* mode switch ladder on PC4 (notes/21) */
#define G7_MODE_RESTART_MAGIC 0x6737534Du  /* "G7SM": restarted for a switch move */
#define G7_SW_SIM_MAGIC       0x67375353u  /* "G7SS": `pwr sw` position active */
#define G7_SW_SIM_BOOTS       6u     /* a simulated position outlives 6 restarts at most */
#define G7_SW_SETTLE_MS    500u   /* dongle <-> BT passes the middle: not a move into it */
/* Same steps as the power-off path (g7_power_target.c OFF_*). */
#define G7_WIRED_DISC_MS   1500u  /* wait for the host to see the disconnect */
#define G7_WIRED_RESEND_MS 200u   /* re-send it (the C2 saw it dropped) */
#define G7_WIRED_SETTLE_MS 200u   /* scan off + log line out, then restart */

/* Accepted switch change (any time): the BT role follows a side at once;
 * the middle never touches BT (a pass-through must not page anyone). */
static void g7_mode_switch(unsigned pos)
{
    g7_sw_moved_t = (u32)jiffies_msec();
    if (pos != G7_SW_MIDDLE) {
        g7_bt_switch_changed(pos);
    } else {
        g7_log("mode: switch middle (raw %d)", (int)g7_sw.raw);
    }
}

/* After guard-stable only: a restart before it would count toward the
 * crash-loop guard (three unstable boots enter UBOOT). */
static void g7_mode_tick(void)
{
    u32 now = (u32)jiffies_msec();
    if (!g7_guard_cleared) {
        return;
    }
    if (g7_restart_stage == 0u) {
        unsigned pos = g7_sw.pos;
        if (!g7_mode_needs_restart(g7_sw_acted, pos)) {
            if (pos != G7_SW_UNKNOWN) {
                g7_sw_acted = (u8)pos;   /* side to side, or back before settling */
            }
            return;
        }
        if ((u32)(now - g7_sw_moved_t) < G7_SW_SETTLE_MS) {
            return;
        }
        g7_log("mode: switch %s -> %s: restarting%s", g7_modesw_name(g7_sw_acted),
               g7_modesw_name(pos), g7_bt_started ? " (disconnecting first)" : "");
        g7_restart_stage = 1u;
        g7_restart_t0 = g7_restart_resend_t = now;
        if (g7_bt_started) {
            g7_bt_halt();
        }
        return;
    }
    if (g7_restart_stage == 1u) {
        int link = g7_bt_started && g7_bt_link_up();
        if (link && (u32)(now - g7_restart_t0) < G7_WIRED_DISC_MS) {
            if ((u32)(now - g7_restart_resend_t) >= G7_WIRED_RESEND_MS) {
                g7_restart_resend_t = now;
                g7_bt_halt();
            }
            return;
        }
        if (g7_bt_started) {
            g7_log("mode: link %s after %u ms", link ? "still up" : "down",
                   (unsigned)(now - g7_restart_t0));
            g7_bt_halt();                   /* link down: scan off */
        }
        g7_restart_stage = 2u;
        g7_restart_t0 = now;
    } else if ((u32)(now - g7_restart_t0) >= G7_WIRED_SETTLE_MS) {
        g7_nv.mode_restart = G7_MODE_RESTART_MAGIC;
        g7_led_off_now();   /* the ring latches its last frame through a reset */
        p33_soft_reset();
    }
}

/* Home press (rising edge) while the radio is held for charging only. */
static void g7_mode_home(void)
{
    if (g7_mode == G7_MODE_CHARGE && g7_bt_wired_hold && !g7_bt_started &&
        g7_sw.pos != G7_SW_MIDDLE && !g7_restart_stage) {
        g7_bt_wired_hold = 0u;
        g7_mode = G7_MODE_WIRELESS;
        g7_bt_start_req = 1u;
        g7_log("mode: Home pressed: %s, BT starting", g7_mode_name(g7_mode));
    }
}

/* Guard-stable: the one mode decision of this boot. */
/* WIRED: no host opened the gamepad this long after the mode decision
 * (a charger, or a host that is off): ring dark, as stock "wire pc wait usb
 * connect over time" (stock then sleeps; we stay on while 5 V is present
 * and still answer a host that turns up). notes/16. */
#define G7_WIRED_HOST_WAIT_MS 15000u
static u32 g7_wired_t0;

static void g7_mode_decide(void)
{
    int from_switch = g7_nv.mode_restart == G7_MODE_RESTART_MAGIC;
    int ext = g7_ext_power();
    g7_nv.mode_restart = 0u;
    if (g7_nv.sw_sim_magic == G7_SW_SIM_MAGIC && g7_nv.sw_sim_boots-- == 0u) {
        g7_nv.sw_sim_magic = 0u;
        g7_log("mode: switch simulation expired");
    }
    g7_mode = g7_mode_boot(g7_sw.pos, ext, g7_power_wake_eff(), from_switch);
    g7_sw_acted = g7_sw.pos;
    g7_log("mode: %s (switch %s, 5 V %u, wake 0x%02x%s)", g7_mode_name(g7_mode),
           g7_modesw_name(g7_sw.pos), (unsigned)ext, (unsigned)g7_power_wake_eff(),
           from_switch ? ", after a switch move" : "");
    if (g7_mode == G7_MODE_WIRED) {
        g7_wired_t0 = (u32)jiffies_msec();
        g7_usb_want_hid = 1u;       /* the log task re-enumerates with the gamepad */
    }
    if (g7_mode != G7_MODE_WIRELESS) {
        g7_bt_wired_hold = 1u;
    } else if (!g7_bt_auto_skip && !g7_bt_started && g7_bt_auto_enabled()) {
        g7_bt_start_req = 1u;
    }
}

/* Switch ADC sample, or the `pwr sw` simulated position (unattended tests).
 * Moving the real switch ends the simulation. */
static int g7_sw_sample(void)
{
    int raw = g7_adc_read_avg(G7_SW_ADC_CH, 4u);
    if (g7_nv.sw_sim_magic != G7_SW_SIM_MAGIC) {
        return raw;
    }
    if (g7_modesw_classify(raw, g7_nv.sw_sim_real) != g7_nv.sw_sim_real) {
        g7_nv.sw_sim_magic = 0u;
        g7_log("mode: switch moved by hand: simulation off");
        return raw;
    }
    return (int)g7_nv.sw_sim_raw;
}

/* `pwr sw dongle|mid|bt|auto`, `pwr home` (g7_power_target.c). */
void g7_mode_sim_switch(int pos)
{
    static const u16 raw[3] = {0u, 508u, 1017u};   /* measured levels, notes/21 */
    if (pos < 0 || pos > 2) {
        g7_nv.sw_sim_magic = 0u;
        g7_log("mode: switch simulation off");
        return;
    }
    g7_nv.sw_sim_real = (u32)g7_modesw_classify(g7_adc_read_avg(G7_SW_ADC_CH, 4u),
                                                g7_sw.pos);
    g7_nv.sw_sim_raw = raw[pos];
    g7_nv.sw_sim_boots = G7_SW_SIM_BOOTS;
    g7_nv.sw_sim_magic = G7_SW_SIM_MAGIC;
    g7_log("mode: switch simulated at %s (real %s; moving it ends this)",
           g7_modesw_name((unsigned)pos), g7_modesw_name(g7_nv.sw_sim_real));
}

void g7_mode_sim_home(void)
{
    g7_home_sim = 1u;
}

/* CDC `btauto 0|1`: survives soft/WDT resets (.g7_noinit), not power-off. */
void g7_bt_auto_set(int on)
{
    g7_nv.bt_auto_off = on ? 0u : G7_BTAUTO_OFF_MAGIC;
}

int g7_bt_auto_enabled(void)
{
    return g7_nv.bt_auto_off != G7_BTAUTO_OFF_MAGIC;
}

/* CDC `bt id <tag>`: Bluetooth identity for the next BT start.  Survives
 * soft/WDT resets (.g7_noinit); a power cycle fails the magic, so 0. */
#define G7_BTID_MAGIC 0x67374944u /* "G7ID" */
#define G7_BTID_MAX   16u

void g7_bt_id_set(unsigned id)
{
    g7_nv.bt_id = id;
    g7_nv.bt_id_magic = id ? G7_BTID_MAGIC : 0u;
}

unsigned g7_bt_id_get(void)
{
    return (g7_nv.bt_id_magic == G7_BTID_MAGIC && g7_nv.bt_id < G7_BTID_MAX)
               ? (unsigned)g7_nv.bt_id : 0u;
}

/* Autostart policy: skip once when the previous boot had BT armed
 * (g7_btsnap, captured by the frozen g7_guard_boot) and that session ended
 * abnormally: watchdog reset, a new crash record, or g7_bt_start() never
 * returned.  Returns 0 to start, else a reason code. */
static u32 g7_bt_auto_decide(void)
{
    if (!g7_bt_auto_enabled()) {
        return 1u;  /* btauto 0 */
    }
    if (g7_btsnap.valid) {
        if (g7_boot_rst_src == G7_RST_SRC_WDT) {
            return 2u;
        }
        if (g7_nv.crash_count != g7_nv.bt_crash_base) {
            return 3u;
        }
        if (!(g7_btsnap.bits & G7_BTMARK_START_RETURN)) {
            return 4u;
        }
    }
    return 0u;
}

static void g7_crumb(int n)
{
    g7_nv.last[g7_nv.boots & 15u] = (u8)n;
}

void g7_btmark(u32 bit, u32 val)
{
    if (g7_nv.bt_magic != G7_BTMARK_MAGIC) {
        if (bit != G7_BTMARK_WDT_ARMED) {
            return;   /* only record once btstart has armed the run */
        }
        g7_nv.bt_magic = G7_BTMARK_MAGIC;
        g7_nv.bt_bits = 0u;
        g7_nv.bt_seq = 0u;
        g7_nv.bt_task[0] = '\0';
    }
    g7_nv.bt_ring_bit[g7_nv.bt_seq & 15u] = bit;
    g7_nv.bt_ring_val[g7_nv.bt_seq & 15u] = val;
    g7_nv.bt_bits |= bit;
    g7_nv.bt_last_bit = bit;
    g7_nv.bt_last_val = val;
    g7_nv.bt_seq++;
}

void g7_btmark_task(const char *name)
{
    u32 i = 0u;
    if (g7_nv.bt_magic != G7_BTMARK_MAGIC) {
        return;
    }
    if (name) {
        for (; i < sizeof(g7_nv.bt_task) - 1u && name[i]; i++) {
            g7_nv.bt_task[i] = name[i];
        }
    }
    g7_nv.bt_task[i] = '\0';
}

__attribute__((noinline, noreturn))
void g7_crash_reset(u32 kind, u32 reti, u32 rete, u32 rets)
{
    g7_nv.crash_magic = G7_CRASH_MAGIC;
    g7_nv.crash_count++;
    g7_nv.crash_kind = kind;
    g7_nv.crash_reti = reti;
    g7_nv.crash_rete = rete;
    g7_nv.crash_rets = rets;
    g7_nv.crash_bt_step = g7_bt_step;
    g7_crumb(0xC0u | (kind & 0x0Fu));
    local_irq_disable();
    G7_CLOCK_PWR_CON |= G7_PWR_CON_RESET_BIT;
    for (;;) {
        __asm__ volatile("nop");
    }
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
    /* Never leave the 4 s watchdog running into MaskROM UBOOT. */
    wdt_close();
    g7_isp_reason = reason;
    g7_enter_isp();
}

static void g7_guard_boot(void)
{
    if (g7_nv.magic == G7_GUARD_MAGIC && g7_nv.bt_magic == G7_BTMARK_MAGIC) {
        g7_btsnap.valid = 1u;
        g7_btsnap.bits = g7_nv.bt_bits;
        g7_btsnap.seq = g7_nv.bt_seq;
        for (u32 i = 0; i < 16u; i++) {
            g7_btsnap.ring_bit[i] = g7_nv.bt_ring_bit[i];
            g7_btsnap.ring_val[i] = g7_nv.bt_ring_val[i];
        }
        for (u32 i = 0; i < sizeof(g7_btsnap.task); i++) {
            g7_btsnap.task[i] = g7_nv.bt_task[i];
        }
        g7_btsnap.task[sizeof(g7_btsnap.task) - 1u] = '\0';
    }
    g7_nv.bt_magic = 0u;   /* disarm before any boot-time task_create */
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
        g7_nv.crash_magic = 0;
        g7_nv.crash_count = 0;
        g7_nv.crash_kind = 0;
        g7_nv.crash_reti = 0;
        g7_nv.crash_rete = 0;
        g7_nv.crash_rets = 0;
        g7_nv.crash_bt_step = 0;
        g7_nv.bt_magic = 0;
        g7_nv.mode_restart = 0;
        g7_nv.sw_sim_magic = 0;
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

void g7_guard_clear_run(void)
{
    g7_nv.run = 0;
    g7_boot_run = 0;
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
    /* SDK log_print() is replaced by a strong no-op in sdk_stubs.c, and
     * log_early_init() is intentionally not called: the SDK logger takes a
     * mutex and can call local_irq_enable() from usb_isr() context.  Our CDC
     * logger (g7_log) is independent of it. */
    g7_stack_magic_fill();
    wdt_close();
    port_init();
    /* Release the pad/analog latch. The library's soft-off
     * (power_set_soft_poweroff) sets P3_ANA_LAT to 0xFF and only
     * power_wakeup_init() clears it; the SDK calls that at board init, we
     * only before soft-off. Without this, after a Home or 5 V wake from
     * soft-off every pad stays frozen (keys, LEDs, I2C, ADC dead, and the
     * UBOOT combo below unreadable) until a PMU reset. 0 is its power-on
     * value, so on any other boot this changes nothing. notes/22. */
    p33_tx_1byte(G7_P3_ANA_LAT, 0u);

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
     * Boot straight at G7_SYS_HZ (48 MHz) and never switch the sys clock once
     * the tick timer and USB are live: a runtime PLL switch would re-scale
     * the 10 ms OS tick and could kill the active USB CDC link.  Runs after
     * g7_board_isp_combo() above, so the power-on UBOOT combo is unaffected. */
    clk_early_init(G7_SYS_CLOCK_INPUT_PLL_BT_OSC, 24000000u, G7_SYS_HZ);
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
    /* Watchdog always on from here: only the app_core loop (and the btstart
     * trace/initcall points) feed it via g7_wdt_kick(). */
    wdt_init(WDT_4S);
    g7_wdt_kick();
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
/* Physical buttons (G7_BIT(G7_BTN_*)) as of the last app_core tick: the OTA
 * commit confirmation reads View+Menu from here (g7_ota_target.c). */
uint32_t g7_app_buttons(void) { return g_engine_in.buttons; }
static g7_output_t g_engine_out;
g7_lq_t g7_lq;                     /* link quality (CDC `lq`, g7_bt.c, notes/28) */

/* What the reports carry besides the buttons, as one number: a change in it
 * is a change a report has to deliver.  noinline: inlined, it grew the
 * app_core loop's frame and the compiler spilled with the 16-bit
 * `[sp+128] = r9` form, which pi32emu cannot execute (emu-test trap). */
__attribute__((noinline)) static uint32_t g7_lq_sig(const g7_output_t *o)
{
    uint32_t h = o->gamepad_buttons;
    const int32_t v[] = { o->lx, o->ly, o->rx, o->ry, o->lt, o->rt, o->mouse_dx, o->mouse_dy,
                          o->wheel, o->mouse_buttons, o->kbd_modifiers };
    for (unsigned i = 0; i < sizeof v / sizeof v[0]; i++) {
        h = h * 31u + (uint32_t)v[i];
    }
    for (unsigned i = 0; i < 10u; i++) {
        h = h * 31u + o->kbd_keys[i];
    }
    return h;
}
/* Debounced key1 (raw bits + trigger virtual bits): M is not a logical ID. */
static uint32_t g7_key1_accepted;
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
    /* M (raw key1 bit 22) has no stock logical ID: take it debounced. */
    if (g7_key1_accepted & G7_KEY1_M) {
        buttons |= G7_BIT(G7_BTN_M);
    }
    in->buttons = buttons;
    /* hjc723 sticks (g7_stick_target.c), ly/ry up-positive.  The core
     * (g7_input/g7_engine/g7_hid) works in -2048..2047; the stick pipeline
     * in -32767..32767 (HYPOTHESES #28: feeding it unscaled saturated every
     * deflection past ~6 %). */
    in->lx = (int16_t)(g7_stick_out(0) / 16);
    in->ly = (int16_t)(g7_stick_out(1) / 16);
    in->rx = (int16_t)(g7_stick_out(2) / 16);
    in->ry = (int16_t)(g7_stick_out(3) / 16);
    /* Analog hall triggers (g7_trig_target.c): stock report builder
     * 0x1e1d85c scales the 0..1023 output by 255/1023. */
    (void)logical;
    in->lt = g7_trig_hid(0);
    in->rt = g7_trig_hid(1);
}

extern int g7_bt_report_xb(void); /* `bt id vizier` toward a BT host (g7_bt.c) */
/* LE test build (g7_bt.c, G7_BLE=1); stubs in the normal and emulator images. */
extern int g7_ble_connected(void);
extern int g7_ble_send_gamepad(const uint8_t *rpt, uint16_t len);
volatile uint8_t g7_ble_bench;     /* CDC `ble bench 0|1` */
volatile uint8_t g7_ble_cbench;    /* CDC `ble cbench 0|1` (Classic link timing) */
volatile uint32_t g7_loop_hist[6];  /* app loop work ms <1 <2 <4 <8 <16 >=16 (CDC `ble`) */
/* Summed ms per app loop section (CDC `ble`): keys, trig, stick, led, imu,
 * engine, send, rest.  1 ms clock, so only the averages over many passes mean much. */
volatile uint32_t g7_prof_ms[8];
/* File statics + noinline: locals here pushed g7_app_core_task's frame past
 * [sp+0x80], which pi32emu cannot execute (preflight emu-test). */
static uint32_t g7_prof_t, g7_loop_t0;

static void __attribute__((noinline)) g7_prof_mark(int i)
{
    uint32_t n = (uint32_t)jiffies_msec();
    g7_prof_ms[i] += n - g7_prof_t;
    g7_prof_t = n;
}

static void __attribute__((noinline)) g7_prof_loop_start(void)
{
    g7_loop_t0 = g7_prof_t = (uint32_t)jiffies_msec();
}

static void __attribute__((noinline)) g7_prof_loop_end(void)
{
    g7_prof_mark(7);
    uint32_t w = g7_prof_t - g7_loop_t0;
    g7_loop_hist[w < 1u ? 0 : w < 2u ? 1 : w < 4u ? 2 : w < 8u ? 3 : w < 16u ? 4 : 5]++;
}

/* ---- App loop period (CDC `loop`, notes/30) -----------------------------
 * 2/4/6/8 ms (default 4 since 2027-01-01): the SDK usr_timer (timer1_isr,
 * 2 ms base, ISR context) posts a semaphore every N ms; a pass that overruns
 * starts the next one at once.  Only once the boot guard has cleared and a
 * host is connected (BT link up, or the USB gamepad opened in wired mode):
 * boot, pairing, charging and idle keep the 10 ms OS tick (os_time_dly(1)),
 * so the guard's 300 scans stay ~3 s and no battery goes to a loop with
 * nothing to send.  0 = always the OS tick.  The pend has a 2-tick (20 ms)
 * fallback, so a dead timer can never stop this watchdog-feeding loop.
 * Everything timed in the loop is in milliseconds, not passes (notes/30). */
#define G7_LOOP_DEFAULT_MS 4u
extern int os_sem_create(void *sem, int cnt);
extern int os_sem_pend(void *sem, int timeout);
extern int os_sem_post(void *sem);
extern uint16_t usr_timer_add(void *priv, void (*func)(void *priv), uint32_t msec,
                              uint8_t priority);
static uint32_t g7_loop_sem[24];   /* OS_SEM = StaticSemaphore_t: 80 B, align 4 (measured) */
static volatile uint8_t g7_loop_ms = G7_LOOP_DEFAULT_MS, g7_loop_div = G7_LOOP_DEFAULT_MS / 2u;
static volatile uint8_t g7_loop_cnt, g7_loop_pending, g7_loop_fast;
static uint8_t g7_loop_timer_on;
static volatile uint32_t g7_loop_posts, g7_loop_timeouts;

static void g7_loop_timer_cb(void *priv)
{
    (void)priv;
    if (g7_loop_ms == 0u || ++g7_loop_cnt < g7_loop_div) {
        return;
    }
    g7_loop_cnt = 0u;
    if (!g7_loop_pending) {
        g7_loop_pending = 1u;
        g7_loop_posts++;
        (void)os_sem_post(g7_loop_sem);
    }
}

/* A host that takes reports is connected (see the comment above). */
static int __attribute__((noinline)) g7_loop_host_up(void)
{
    if (!g7_guard_cleared) {
        return 0;
    }
    if (g7_mode == G7_MODE_WIRED) {
        return g7_usb_hid_ready();
    }
    return g7_bt_started && g7_bt_connected();
}

static void __attribute__((noinline)) g7_loop_wait(void)
{
    g7_loop_fast = (uint8_t)(g7_loop_ms != 0u && g7_loop_host_up());
    if (g7_loop_fast) {
        if (!g7_loop_timer_on) {        /* created here, by app_core only */
            (void)os_sem_create(g7_loop_sem, 0);
            (void)usr_timer_add(NULL, g7_loop_timer_cb, 2u, 1u);
            g7_loop_timer_on = 1u;
        }
        if (os_sem_pend(g7_loop_sem, 2) != 0) {
            g7_loop_timeouts++;
        }
        g7_loop_pending = 0u;   /* a post during the next pass = run again at once */
    } else {
        os_time_dly(1);
    }
}

extern volatile uint8_t g7_ble_cbench;
extern volatile uint32_t g7_key_scan_count;
extern uint32_t g7_bt_send_ms, g7_bt_send_n;

static int g7_loop_word(const char *a, const char *w)
{
    while (*w) {
        if (*a++ != *w++) {
            return 0;
        }
    }
    return 1;
}

/* Clock tree as the SDK reports it (boot log and CDC `clk`).  The ADC,
 * MCPWM and SPI names return the lsb clock; "timer" is the usr_timer source. */
extern int clk_get(const char *name);
extern u32 clock_get_hsb_freq(void);
void g7_clk_log(void)
{
    /* kHz keeps the line under G7_LOG_LINE. */
    g7_log("clk kHz: sys=%u hsb=%u lsb=%u adc=%u uart=%u timer=%u want=%u",
           (unsigned)clk_get("sys") / 1000u, (unsigned)clock_get_hsb_freq() / 1000u,
           (unsigned)clk_get("lsb") / 1000u, (unsigned)clk_get("adc") / 1000u,
           (unsigned)clk_get("uart") / 1000u, (unsigned)clk_get("timer") / 1000u,
           (unsigned)(G7_SYS_HZ / 1000u));
}

void g7_loop_console(const char *a)
{
    while (*a == ' ' || *a == '\t') {
        a++;
    }
    if (g7_loop_word(a, "reset")) {
        for (int i = 0; i < 8; i++) {
            g7_prof_ms[i] = 0u;
        }
        for (int i = 0; i < 6; i++) {
            g7_loop_hist[i] = 0u;
        }
        g7_bt_send_ms = g7_bt_send_n = 0u;
        g7_loop_posts = g7_loop_timeouts = 0u;
    } else if (g7_loop_word(a, "bench")) {
        g7_ble_cbench = (a[5] == ' ' && a[6] == '1') ? 1u : 0u;
        g7_log("loop: Classic bench %s (zero-motion mouse report every pass, sequence in the pad byte)",
               g7_ble_cbench ? "on" : "off");
        return;
    } else if (*a >= '0' && *a <= '9') {
        unsigned ms = 0;
        while (*a >= '0' && *a <= '9') {
            ms = ms * 10u + (unsigned)(*a++ - '0');
        }
        if (ms != 0u && (ms < 2u || ms > 8u || (ms & 1u))) {
            g7_log("loop: period must be 0 (OS tick) or 2, 4, 6, 8 ms");
            return;
        }
        g7_loop_cnt = 0u;
        g7_loop_div = (uint8_t)(ms / 2u);
        g7_loop_ms = (uint8_t)ms;
    }
    g7_log("loop: period %u ms with a host, now %s (0 = always the 10 ms OS tick)",
           (unsigned)g7_loop_ms, g7_loop_fast ? "on the timer" : "on the OS tick");
    g7_log("loop: passes %lu at %lu ms, posts %lu, timeouts %lu",
           (unsigned long)g7_key_scan_count, (unsigned long)jiffies_msec(),
           (unsigned long)g7_loop_posts, (unsigned long)g7_loop_timeouts);
    g7_log("loop: work ms <1:%lu <2:%lu <4:%lu <8:%lu <16:%lu >=16:%lu",
           (unsigned long)g7_loop_hist[0], (unsigned long)g7_loop_hist[1],
           (unsigned long)g7_loop_hist[2], (unsigned long)g7_loop_hist[3],
           (unsigned long)g7_loop_hist[4], (unsigned long)g7_loop_hist[5]);
    g7_log("loop: ms keys %lu trig %lu stick %lu led %lu imu %lu engine %lu send %lu rest %lu",
           (unsigned long)g7_prof_ms[0], (unsigned long)g7_prof_ms[1],
           (unsigned long)g7_prof_ms[2], (unsigned long)g7_prof_ms[3],
           (unsigned long)g7_prof_ms[4], (unsigned long)g7_prof_ms[5],
           (unsigned long)g7_prof_ms[6], (unsigned long)g7_prof_ms[7]);
    g7_log("loop: Classic send ms/calls %lu/%lu, trig div %lu",
           (unsigned long)g7_bt_send_ms, (unsigned long)g7_bt_send_n,
           (unsigned long)g7_adc_trig_div);
}
static uint8_t g_rpt_xb;           /* set per send pass: BT, not the USB cable */

static void g7_encode_report(uint32_t idx, const g7_output_t *out, uint8_t *buf)
{
    if (idx == 0u) {
        if (g_rpt_xb) {
            g7_hid_gamepad_report_xb(out, buf);
        } else {
            g7_hid_gamepad_report(out, buf);
        }
    } else if (idx == 1u) {
        g7_hid_consumer_report(out, buf);
    } else if (idx == 2u) {
        g7_hid_keyboard_report(out, buf);
    } else {
        g7_hid_mouse_report(out, buf);
    }
}

/* Relative mouse motion (gyro, cursor keys, wheel) accumulates here until a
 * report goes out: a busy BT link must not lose motion, and equal non-zero
 * deltas on consecutive ticks are real motion, not a duplicate report. */
static int32_t g_macc_x, g_macc_y, g_macc_w;
static int32_t g_msent_x, g_msent_y, g_msent_w;
static g7_output_t g_mouse_out;
volatile uint32_t g7_mouse_reports;

static int32_t g7_clamp32(int32_t v, int32_t lim)
{
    return v > lim ? lim : v < -lim ? -lim : v;
}

static void __attribute__((noinline)) g7_mouse_accumulate(int connected)
{
    if (!connected) {
        g_macc_x = g_macc_y = g_macc_w = 0;
        return;
    }
    g_macc_x = g7_clamp32(g_macc_x + g_engine_out.mouse_dx, 200000);
    g_macc_y = g7_clamp32(g_macc_y + g_engine_out.mouse_dy, 200000);
    g_macc_w = g7_clamp32(g_macc_w + g_engine_out.wheel, 1000);
}

/* Encode report idx; returns 1 when it carries motion (send even if equal). */
static int __attribute__((noinline)) g7_report_prepare(uint32_t idx, uint8_t *buf)
{
    if (idx != 3u) {
        g7_encode_report(idx, &g_engine_out, buf);
        return 0;
    }
    g_mouse_out = g_engine_out;
    g_msent_x = g7_clamp32(g_macc_x, 32767);
    g_msent_y = g7_clamp32(g_macc_y, 32767);
    g_msent_w = g7_clamp32(g_macc_w, 127);
    g_mouse_out.mouse_dx = (int16_t)g_msent_x;
    g_mouse_out.mouse_dy = (int16_t)g_msent_y;
    g_mouse_out.wheel = (int8_t)g_msent_w;
    g7_encode_report(idx, &g_mouse_out, buf);
    return (g_msent_x | g_msent_y | g_msent_w) != 0;
}

static void __attribute__((noinline)) g7_report_sent(uint32_t idx)
{
    if (idx == 3u) {
        g7_mouse_reports++;
        g_macc_x -= g_msent_x;
        g_macc_y -= g_msent_y;
        g_macc_w -= g_msent_w;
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
static void g7_apply_test_override(uint32_t now_ms, int up)
{
    if (g7_bt_test_req != 0u && up) {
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
/* Mode switch (PC4 ADC chA ladder, notes/21), sampled every 50 ms. */
g7_modesw_t g7_sw = {G7_SW_UNKNOWN, G7_SW_UNKNOWN, 0, -1};
#define G7_SW_EVERY_MS  50u  /* was every 5th scan of the 10 ms tick (notes/30) */
static uint32_t g7_sw_next;

/* Time-based cadences, independent of the loop rate (notes/30).  File
 * statics + noinline keep g7_app_core_task's frame small (pi32emu). */
static int __attribute__((noinline)) g7_sw_due(uint32_t now)
{
    if ((int32_t)(now - g7_sw_next) < 0) {
        return 0;
    }
    g7_sw_next = now + G7_SW_EVERY_MS;
    return 1;
}
volatile uint32_t g7_key1_changed;
volatile uint32_t g7_key1_logical;
volatile uint32_t g7_key_scan_count;
volatile uint32_t g7_pled_state;

/* Logical keys -> engine.  Out of line for the same reason as
 * g7_periph_tick: with LTO the engine inlined into app_core pushed its frame
 * past [sp+0x80], which pi32emu cannot execute (2026-12-22). */
static void __attribute__((noinline)) g7_engine_step(uint32_t now_ms)
{
    g7_logical_to_input(g7_key1_logical, &g_engine_in);
    /* A stored/previewed workbench config (notes/18) replaces the previous
     * engine; without one nothing changes. */
    if (!g7_cfg_tick(now_ms, &g_engine_in, &g_engine_out)) {
        g7_engine_tick(&g_engine, now_ms, &g_engine_in, &g_engine_out);
    }
}

/* Per-tick peripherals, kept out of line so g7_app_core_task's frame stays
 * small (pi32emu cannot execute large [sp+imm] stores). */
static void __attribute__((noinline)) g7_periph_tick(uint32_t k1)
{
    uint32_t now = (uint32_t)jiffies_msec();
    g7_stick_tick(k1, now);
    g7_prof_mark(2);
    /* Ring (user rule 2026-12-26): solid = connected, blink = not, fast
     * blink = waiting to be paired. In the middle the cable is the link:
     * solid once the host opened the wired gamepad, blink while waiting,
     * dark after G7_WIRED_HOST_WAIT_MS without a host (a charger). */
    int bt = G7_LED_BT_OFF;
    if (g7_bt_started) {
        bt = g7_bt_connected() ? G7_LED_BT_CONNECTED
           : g7_bt_pairing()   ? G7_LED_BT_PAIR : G7_LED_BT_SEARCH;
    } else if (g7_mode == G7_MODE_WIRED) {
        bt = g7_usb_hid_ready() ? G7_LED_BT_CONNECTED
           : now - g7_wired_t0 < G7_WIRED_HOST_WAIT_MS ? G7_LED_BT_SEARCH : G7_LED_BT_IDLE;
    } else if (g7_mode == G7_MODE_CHARGE) {
        bt = G7_LED_BT_IDLE;            /* charging only: dark until Home */
    }
    /* LEDs only after the guard-stable mark (~3 s), like BT autostart: early
     * boot stays exactly as before.  Except a wake by Home: the ring is amber
     * from the first tick while Home is held to turn on (g7_power). */
    if (g7_guard_cleared || g7_power_led_early()) {
        g7_led_tick(now, bt);
    }
    g7_prof_mark(3);
    if (g7_guard_cleared) {
        g7_imu_tick(now);                /* IMU init + sample (notes/19) */
    }
    g7_prof_mark(4);
}

/* ~0.5 Hz PLED heartbeat (1 s on, 1 s off).  Trigger calibration blinks
 * fast: toggles every 100 ms waiting for rest, every 200 ms sweeping. */
static uint32_t g7_pled_last;
volatile uint32_t g7_pled_toggles;   /* emu_smoke checks the heartbeat with it */
static void __attribute__((noinline)) g7_pled_tick(uint32_t now)
{
    int cal = g7_trig_calibrating();
    uint32_t period = cal == 1 ? 100u : cal == 2 ? 200u : 1000u;
    if (g7_pled_last != 0u && now - g7_pled_last < period) {
        return;
    }
    g7_pled_last = now ? now : 1u;
    uint32_t on = (g7_pled_state != 0u) ? 0u : 1u;
    g7_pled_state = on;
    g7_pled_toggles++;
    g7_board_pled_set((int)on);
}

/* Runtime Home+Options: held for G7_COMBO_HOLD_MS, counted from the last scan
 * without it (at the 10 ms tick: the 30th scan in a row, as before), so the
 * hold does not shrink when the loop runs faster (notes/30). */
#define G7_COMBO_HOLD_MS   300u
#define G7_COMBO_MIN_SCANS 10u   /* a stalled pass cannot stand in for the hold */
static uint32_t g7_combo_t0, g7_combo_prev, g7_combo_n;
static int __attribute__((noinline)) g7_combo_held(int held, uint32_t now)
{
    uint32_t prev = g7_combo_prev;
    g7_combo_prev = now;
    if (!held) {
        g7_combo_n = 0u;
        return 0;
    }
    if (g7_combo_n++ == 0u) {
        /* the hold began after the previous scan; credit at most one 10 ms tick */
        g7_combo_t0 = (prev == 0u || now - prev > 10u) ? now - 10u : prev;
    }
    return g7_combo_n >= G7_COMBO_MIN_SCANS && now - g7_combo_t0 >= G7_COMBO_HOLD_MS;
}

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
    if (g7_nv.crash_count != 0u) {
        g7_log("crash: kind=%u n=%u bt=0x%x",
               (unsigned)g7_nv.crash_kind, (unsigned)g7_nv.crash_count,
               (unsigned)g7_nv.crash_bt_step);
        g7_log("crash: reti=%08x rete=%08x rets=%08x",
               (unsigned)g7_nv.crash_reti, (unsigned)g7_nv.crash_rete,
               (unsigned)g7_nv.crash_rets);
    } else {
        g7_log("crash: none");
    }
    if (g7_btsnap.valid) {
        g7_log("btmark: bits=0x%x seq=%u task=%s",
               (unsigned)g7_btsnap.bits, (unsigned)g7_btsnap.seq,
               g7_btsnap.task);
        u32 n = g7_btsnap.seq < 16u ? g7_btsnap.seq : 16u;
        for (u32 k = 0; k < n; k++) {
            u32 idx = (g7_btsnap.seq - n + k) & 15u;
            g7_log("btmark[%u]: bit=0x%x val=0x%x",
                   (unsigned)(g7_btsnap.seq - n + k),
                   (unsigned)g7_btsnap.ring_bit[idx],
                   (unsigned)g7_btsnap.ring_val[idx]);
        }
    } else {
        g7_log("btmark: none");
    }
    g7_bt_auto_skip = g7_bt_auto_decide();
    if (g7_bt_auto_skip) {
        g7_log("bt: autostart skipped (reason=%u: 1 btauto off, 2 wdt reset, "
               "3 crash, 4 start never returned); send btstart",
               (unsigned)g7_bt_auto_skip);
    } else {
        g7_log("bt: autostart after guard-stable (btauto 0 to disable)");
    }
    g7_clk_log();
    g7_adc_clock_init();    /* ADC dividers from clk_get("adc") (lsb) */
    /* Hall triggers: stock factory calibration + our 0x1F80 record. */
    g7_trig_init();
    g7_stick_init();
    g7_cfg_init();      /* workbench config (EEPROM 0x0C00/0x1C00), notes/18 */
    g7_power_boot();    /* 5 V detect, wake source, battery (notes/22) */
    g7_rumble_boot();   /* MCPWM rumble motors, all off (notes/23) */
    static uint32_t prev_k1 = 0xFFFFFFFFu;
    uint32_t prev_k2 = 0xFFFFFFFFu;
    uint32_t watch_div = 0u;
    for (;;) {
        g7_prof_loop_start();           /* loop work time + sections (CDC `ble`) */
        g7_wdt_kick();
        if ((++watch_div & 15u) == 0u) {
            g7_log_watch();             /* console health, ~every 160 ms */
        }
        if (g7_wdtest == 1u) {          /* watchdog self-test: IRQs-off hang */
            local_irq_disable();
            for (;;) {
                __asm__ volatile("nop");
            }
        } else if (g7_wdtest == 2u) {   /* blocked app_core, idle task runs */
            for (;;) {
                os_time_dly(10);
            }
        }
        if (g7_bt_start_req && !g7_bt_started && g7_sw.pos == G7_SW_MIDDLE) {
            /* Middle = USB only: no start path (autostart, Home, console
             * `btstart`) runs the radio there. */
            g7_bt_start_req = 0u;
            g7_bt_wired_hold = 1u;
            g7_log("btstart: refused: switch in the middle (USB only)");
        }
        if (g7_bt_start_req && !g7_bt_started) {
            g7_log("btstart: calling g7_bt_start step=0x%x",
                   (unsigned)g7_bt_step);
            /* Yield one tick so the prio-5 log task flushes the pre-call
             * line before g7_bt_start() can hang/crash. */
            os_time_dly(1);
            /* The always-on 4 s watchdog turns a hang into a reset;
             * .g7_noinit btmark breadcrumbs survive it. */
            g7_nv.bt_magic = 0u;
            g7_nv.bt_crash_base = g7_nv.crash_count;
            g7_btmark(G7_BTMARK_WDT_ARMED, 0u);
            g7_wdt_kick();
            int bt_rc = g7_bt_start();
            g7_wdt_kick();
            g7_btmark(G7_BTMARK_START_RETURN, (u32)bt_rc);
            {
                extern volatile uint32_t g7_syscfg_reads, g7_syscfg_writes,
                    g7_syscfg_last_id;
                g7_log("btstart: syscfg reads=%u writes=%u last=0x%x",
                       (unsigned)g7_syscfg_reads, (unsigned)g7_syscfg_writes,
                       (unsigned)g7_syscfg_last_id);
            }
            g7_bt_start_req = 0u;
            g7_bt_started = 1u;
            g7_log("btstart: rc=%d step=0x%x ready=%u", bt_rc,
                   (unsigned)g7_bt_step, (unsigned)g7_bt_ready);
        }
        uint32_t k1 = 0u;
        uint32_t k2 = 0u;
        uint32_t changed;

        g7_prof_mark(7);                /* watch/bt start bookkeeping -> rest */
        g7_board_key_scan(&k1, &k2);
        g7_prof_mark(0);
        g7_key1_raw = k1;
        g7_key2_raw = k2;
        /* Hall triggers: nonzero output sets virtual key1 bits 12/13 like
         * stock 0x1e16dba/0x1e16de4, before debouncing (g7_key1_raw stays
         * the pure pin scan). */
        changed = g7_key_debounce_step(&key_db, k1 |
            g7_trig_tick(k1, g7_key1_logical, (uint32_t)jiffies_msec()));
        g7_key1_changed = changed;
        g7_prof_mark(1);
        /* Same task as the trigger ADC sampling above: never concurrent. */
        if (g7_sw_due((uint32_t)jiffies_msec()) &&
            g7_modesw_step(&g7_sw, g7_sw_sample())) {
            g7_mode_switch(g7_sw.pos);
        }
        g7_mode_tick();
        g7_key1_logical = g7_keys_logical_mask(key_db.accepted);
        g7_key1_accepted = key_db.accepted;
        g7_prof_mark(7);                /* mode switch/tick -> rest */
        g7_periph_tick(k1);             /* stick/led/imu timed inside */
        g7_key_scan_count++;
        /* Runtime UBOOT safety net: holding Home+Options (the stock update
         * combo) for ~300 ms enters the bootloader even if it was missed at
         * power-on.  Normal boot still passes the early g7_board_isp_combo(). */
        if (g7_combo_held((k1 & 0x140000u) == 0x140000u, (uint32_t)jiffies_msec())) {
            g7_nv.run = 0;
            g7_boot_run = 0;
            g7_crumb(0xB0);
            g7_request_isp(G7_ISP_REASON_COMBO);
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
            /* BT autostart only after the boot is marked stable, so early
             * boot / USB-CDC recovery is never gated on the BT stack. */
            g7_mode_decide();
        }
        /* Home press while BT is up but not connected: page the last host. */
        {
            static uint32_t prev_logical;
            uint32_t home = G7_ID_BIT(G7_ID_HOME);
            if (((g7_key1_logical & home) && !(prev_logical & home)) || g7_home_sim) {
                g7_home_sim = 0u;
                if (g7_bt_started) {
                    g7_bt_request_reconnect();
                } else {
                    g7_mode_home();
                }
            }
            prev_logical = g7_key1_logical;
        }

        /* Stage-2: map accepted logical keys through the stateful engine and
         * emit changed unified HID reports: over Classic BT, or on the cable
         * in WIRED mode (switch in the middle; the same report bytes). */
        uint32_t now_ms = (uint32_t)jiffies_msec();
        g7_engine_step(now_ms);
        g7_prof_mark(5);
        int wired_pad = g7_mode == G7_MODE_WIRED;
        if (g7_bt_started || wired_pad) {
            int up;
            if (wired_pad) {
                up = g7_usb_hid_ready();
                g7_apply_test_override(now_ms, up);
            } else {
                g7_apply_test_override(now_ms, g7_bt_connected());
                g7_bt_poll(now_ms);
                up = g7_bt_connected();
                static uint8_t lq_init;
                if (!lq_init) {
                    lq_init = 1;
                    g7_lq_reset(&g7_lq, now_ms);
                }
                g7_lq_scan(&g7_lq, now_ms, g7_key1_logical, g7_lq_sig(&g_engine_out), up);
            }
            g7_mouse_accumulate(up);
            if (!up) {
                for (unsigned i = 0; i < G7_RPT_COUNT; i++) {
                    g_rpt_sent[i] = 0u;
                }
            } else if ((wired_pad || !g7_bt_busy()) && !g7_power_off_pending()) {
                int lq_clean = 1;      /* free link, nothing differed, nothing refused */
                g_rpt_xb = (uint8_t)(!wired_pad && g7_bt_report_xb());
                for (unsigned i = 0; i < G7_RPT_COUNT; i++) {
                    if (!wired_pad && g7_bt_busy()) {
                        break;
                    }
                    uint32_t len = g_rpt_len[i];
                    if (!g7_report_prepare(i, g_rpt_buf[i]) && g_rpt_sent[i] &&
                        g7_buf_equal(g_rpt_buf[i], g_rpt_last[i], len)) {
                        continue;
                    }
                    int rc = wired_pad ? g7_usb_hid_report(g_rpt_buf[i], len)
                                       : g7_bt_send(g_rpt_rid[i], &g_rpt_buf[i][1],
                                                    (uint16_t)(len - 1u));
                    lq_clean = 0;
                    if (rc == 0) {
                        g7_buf_copy(g_rpt_last[i], g_rpt_buf[i], len);
                        g_rpt_sent[i] = 1u;
                        g7_report_sent(i);
                    } else {
                        break;
                    }
                }
                if (lq_clean && !wired_pad) {
                    g7_lq_idle(&g7_lq);
                }
            }
        }

        g7_prof_mark(6);
        /* LE test build (G7_BLE=1, notes/29): the gamepad also goes out as a
         * BLE HID gamepad when a host has connected and encrypted.  `ble bench
         * 1` sends every tick with a sequence number in the pad byte so the
         * host side can measure arrival gaps and losses. */
        if (g7_ble_connected() && g7_mode != G7_MODE_WIRED) {
            static uint8_t ble_last[G7_HID_GAMEPAD_RPT_LEN];
            static uint8_t ble_once, ble_seq;
            uint8_t r[G7_HID_GAMEPAD_RPT_LEN];
            g7_hid_gamepad_report_xb(&g_engine_out, r);
            if (g7_ble_bench) {
                r[G7_HID_GAMEPAD_RPT_LEN - 1u] = ble_seq;
            }
            if (g7_ble_bench || !ble_once || !g7_buf_equal(r, ble_last, sizeof(r))) {
                if (g7_ble_send_gamepad(r, (uint16_t)sizeof(r)) == 0) {
                    g7_buf_copy(ble_last, r, sizeof(r));
                    ble_once = 1u;
                    ble_seq++;
                }
            }
        }

        /* LE test build: `ble cbench 1` sends a zero-motion Classic mouse report
         * every tick with a sequence in the pad byte (hosts ignore it) to time
         * the Classic link next to LE traffic.  Test only: it also reports mouse
         * buttons up. */
        if (g7_ble_cbench && g7_mode != G7_MODE_WIRED) {
            static uint8_t cb_seq;
            uint8_t m[G7_HID_MOUSE_RPT_LEN] = {G7_HID_RID_MOUSE};
            m[G7_HID_MOUSE_RPT_LEN - 1u] = cb_seq;
            if (g7_bt_send(G7_HID_RID_MOUSE, &m[1], (uint16_t)(G7_HID_MOUSE_RPT_LEN - 1u)) == 0) {
                cb_seq++;
            }
        }

        /* Host rumble (BT output report 3) and CDC motor tests. */
        g7_rumble_tick(now_ms);

        /* Battery, idle/no-host/Home-held power-off (notes/22). */
        g7_power_tick(now_ms, g7_key1_logical,
                      g_engine_out.mouse_dx != 0 || g_engine_out.mouse_dy != 0 ||
                      g_engine_out.wheel != 0);

        g7_pled_tick(now_ms);
        g7_prof_loop_end();
        g7_loop_wait();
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
