/* dg_main.c: the G7 Pro receiver's application (notes/19): start-up, the LED,
 * the crash-loop guard's "stable" mark, the us clock, log commands.
 * Derived from c2-open-firmware's boards/dongle/dg_main.c (Apache-2.0). */
#include "system/app_core.h"
#include "system/includes.h"
#include "app_config.h"
#include "app_action.h"
#include "os/os_api.h"

#ifdef CONFIG_DONGLE_FW

#include <string.h>
#include "dongle.h"
#include "gp_log.h"

extern unsigned long jiffies_msec(void);
extern void cpu_reset(void);

/* Symbols the shared SDK patches expect from the firmware (patch_sdk.py). */
volatile u32 gp_uart2_slips, gp_uart2_bogus;
volatile int gp_hid_send_err;
volatile u32 gp_hid_send_errs;

/* Device-level requests the SDK doesn't know: dg_usb.c (the Microsoft OS
 * descriptors in XInput mode). */
extern u32 dg_usb_setup(struct usb_device_t *usb_device, struct usb_ctrlrequest *req);
u32 gp_usb_setup(struct usb_device_t *usb_device, struct usb_ctrlrequest *req)
{
    return dg_usb_setup(usb_device, req);
}

/* ---- A microsecond clock: TIMER1 is the SDK's 2 ms usr_timer base ---------- */
static volatile u32 dg_t1_periods;

static void dg_us_tick(void *priv)
{
    dg_t1_periods++;
#ifdef DG_TEST_RESET_S
    /* Test builds restart by themselves (from an interrupt, so also with every
     * task stuck), which lets the Pico catch the chip with nobody there. */
    if (dg_t1_periods >= DG_TEST_RESET_S * 500) {
        cpu_reset();
    }
#endif
}

u32 dg_us(void)
{
    u32 p, c, prd;
    OS_ENTER_CRITICAL();
    p = dg_t1_periods;
    c = JL_TIMER1->CNT;
    prd = JL_TIMER1->PRD;
    if (JL_TIMER1->CON & BIT(15)) {
        c = JL_TIMER1->CNT;                  /* wrapped: read again after the wrap */
        p++;
    }
    OS_EXIT_CRITICAL();
    return p * 2000 + (prd ? c * 2000 / prd : 0);
}

static void dg_stable(void *priv)
{
    dg_guard_stable();
    gp_log("guard: %u s up, crash-loop count cleared", DG_STABLE_MS / 1000);
}

/* Log commands beyond core/gp_log.c's "boot" and "reset". */
int gp_log_board_command(const char *cmd)
{
    if (dg_bt_command(cmd)) {
        return 1;
    }
    if (!strcmp(cmd, "usb")) {
        dg_usb_dump();
        return 1;
    }
    if (!strcmp(cmd, "help")) {
        gp_log("cmd: boot, reset, usb, stats, bt pair, bt forget, bt disc, bt connect AA:BB:CC:DD:EE:FF, crash");
        return 1;
    }
    if (!strcmp(cmd, "crash")) {             /* test the crash-loop guard: the watchdog resets */
        gp_log("cmd: hanging with interrupts off (watchdog reset)");
        local_irq_disable();
        while (1);
    }
    return 0;
}

/* No button, so a dependable way back: if no host has ever set the USB device
 * up within DG_NO_HOST_S of the start, restart. A Pico sending USB_KEY is not
 * a host, and it catches a restarting chip (8 of 8, notes/19), while a cold
 * plug-in is hit or miss. A computer sets the device up in well under a
 * second; once one has, this never fires again until the next power-up. */
#define DG_NO_HOST_S        30

static void dg_no_host_check(void)
{
    static u16 ticks;
    static u8 seen;
    if (seen) {
        return;
    }
    if (dg_usb_configured()) {
        seen = 1;
        gp_log("usb: set up by a host");
    } else if (++ticks >= DG_NO_HOST_S * 10) {
        gp_log("usb: no host in %u s: restarting", DG_NO_HOST_S);
        cpu_reset();
    }
}

/* The LED (PA09): fast blink searching, solid connected, slow blink waiting
 * for the paired controller. */
static void dg_heartbeat(void *priv)
{
    static u8 on, ticks;
    u8 st = dg_bt_state();
    if (st == DG_BT_CONNECTED) {
        on = 1;
    } else if (st == DG_BT_PAIRING || ++ticks >= 10) {
        ticks = 0;
        on = !on;
    }
    dg_led(on);
    dg_no_host_check();
}

#ifdef DG_TEST_RESET_S
static void dg_test_status(void *priv)
{
    dg_usb_dump();
}
#endif

static void dg_app_start(void)
{
    dg_checkpoint(6);
    usr_timer_add(NULL, dg_us_tick, 2, 1);
    sys_timer_add(NULL, dg_heartbeat, 100);
    gp_log_init();
    gp_log("boot: G7 Pro receiver (rst src %02x, boot %u of the crash-loop guard's 3)",
           dg_boot_rst_src, dg_boot_count);
#ifdef DG_TEST_RESET_S
    gp_log("boot: TEST BUILD: restarts itself every %u s", DG_TEST_RESET_S);
    sys_timer_add(NULL, dg_test_status, 5000);
#endif
    sys_timeout_add(NULL, dg_stable, DG_STABLE_MS);
    dg_bt_init();
}

static int dg_state_machine(struct application *app, enum app_state state, struct intent *it)
{
    if (state == APP_STA_START && it && it->action == ACTION_HID_MAIN) {
        dg_app_start();
    }
    return 0;
}

static int dg_event_handler(struct application *app, struct sys_event *event)
{
    if (dg_bt_event(event)) {
        return 0;
    }
    if (event->type == SYS_DEVICE_EVENT) {
        dg_usb_event(event);                 /* USB host on the cable / gone */
    }
    return 0;                                /* power events (battery) ignored: no battery */
}

static u8 dg_idle_query(void)
{
    return 0;                                /* never low-power sleep */
}

REGISTER_LP_TARGET(dg_lp_target) = {
    .name = "dongle",
    .is_idle = dg_idle_query,
};

static const struct application_operation dg_app_ops = {
    .state_machine  = dg_state_machine,
    .event_handler  = dg_event_handler,
};

REGISTER_APPLICATION(app_dongle) = {
    .name   = "hid_key",                     /* apps/hid/app_main.c starts the app by this name */
    .action = ACTION_HID_MAIN,
    .ops    = &dg_app_ops,
    .state  = APP_STA_DESTROY,
};

#endif
