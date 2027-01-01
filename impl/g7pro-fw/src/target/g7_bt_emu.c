/* Emulator/host stub for the Stage-2 Bluetooth Classic transport.
 *
 * The emulator has no BT controller or stack; this unit provides the same
 * API as src/sdk_bt/g7_bt.c so the target app_main can be linked and run in
 * pi32emu.  No SDK initcalls or BT hardware are touched. */
#include <stdint.h>
#include "g7_bt.h"
#include "g7_log.h"

volatile uint32_t g7_bt_ready;
volatile uint32_t g7_bt_skip_mask;
volatile uint32_t g7_bt_conn;
volatile uint32_t g7_bt_acl_up;
volatile uint32_t g7_bt_tx_busy;
volatile uint32_t g7_bt_sent;
volatile uint32_t g7_bt_errs;
volatile int32_t  g7_bt_last_err;
volatile uint32_t g7_bt_events;
volatile uint32_t g7_bt_retry;
volatile uint32_t g7_bt_drop;
volatile uint32_t g7_bt_unstick;
volatile uint32_t g7_bt_test_req;
int g7_bt_report_xb(void) { return 0; }
uint32_t g7_bt_send_ms, g7_bt_send_n;   /* `loop` console; real ones in g7_bt.c */
int g7_ble_connected(void) { return 0; }
int g7_ble_send_gamepad(const uint8_t *rpt, uint16_t len) { (void)rpt; (void)len; return -1; }
int g7_ble_console_cmd(const char *cmd) { (void)cmd; return 1; }
volatile uint32_t g7_bt_step;

uint8_t g7_bt_mac[6] = {0x02, 'G', '7', 'P', 'R', 'O'};
char g7_bt_name[33] = "GameSir G7 Pro";

int g7_bt_start(void)
{
    return 0;
}

void g7_bt_poll(uint32_t now_ms)
{
    (void)now_ms;
}

int g7_bt_send(uint8_t rid, const uint8_t *payload, uint16_t len)
{
    (void)rid;
    (void)payload;
    (void)len;
    return 1; /* not connected */
}

int g7_bt_connected(void)
{
    return 0;
}

int g7_bt_busy(void)
{
    return 0;
}

void g7_bt_console_cmd(const char *cmd)
{
    (void)cmd;
    g7_log("bt: emu stub; cmds: bt | hidtest <rid>");
}

volatile uint32_t g7_bt_halted;

void g7_bt_halt(void)
{
    g7_bt_halted = 1;
}

int g7_bt_link_up(void)
{
    return 0;
}

int g7_bt_pairing(void)
{
    return 0;
}

void g7_softoff_now(void)
{
    for (;;) {
        __asm__ volatile("idle");
    }
}

uint32_t g7_wkup_pending(void)
{
    return 0;
}

uint32_t g7_wkup_regs(void)
{
    return 0;
}

int g7_pmu_adc(uint32_t sel, uint32_t n, uint32_t delay)
{
    (void)sel; (void)n; (void)delay;
    return -1;
}

uint32_t g7_vbat_from_raw(uint32_t vbat_raw, uint32_t vbg_raw)
{
    (void)vbat_raw; (void)vbg_raw;
    return 0;
}

void g7_bt_request_reconnect(void)
{
}

void g7_bt_switch_changed(unsigned pos)
{
    (void)pos;
}

/* btqos stubs (the emulator has no BT controller) */
static unsigned g7_emu_qos;
void g7_bt_qos_set(unsigned slots) { g7_emu_qos = slots; }
unsigned g7_bt_qos_get(void) { return g7_emu_qos; }

/* Rumble motors (src/sdk_bt/g7_motor.c): the emulator only records duties. */
#include "g7_motor.h"
static unsigned g_emu_duty[G7_MOTOR_N];
int g7_motor_hw_init(void) { return 0; }
void g7_motor_hw_set(unsigned i, unsigned duty) { if (i < G7_MOTOR_N) g_emu_duty[i] = duty; }
unsigned g7_motor_hw_duty(unsigned i) { return i < G7_MOTOR_N ? g_emu_duty[i] : 0u; }
uint32_t g7_motor_hw_pr(unsigned i) { (void)i; return 0u; }
uint32_t g7_motor_hw_clk(void) { return 0u; }
void g7_motor_hw_off(void) { for (unsigned i = 0; i < G7_MOTOR_N; i++) g_emu_duty[i] = 0u; }
