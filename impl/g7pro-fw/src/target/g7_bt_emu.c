/* Emulator/host stub for the Stage-2 Bluetooth Classic transport.
 *
 * The emulator has no BT controller or stack; this unit provides the same
 * API as src/sdk_bt/g7_bt.c so the target app_main can be linked and run in
 * pi32emu.  No SDK initcalls or BT hardware are touched. */
#include <stdint.h>
#include "g7_bt.h"
#include "g7_log.h"

volatile uint32_t g7_bt_ready;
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
