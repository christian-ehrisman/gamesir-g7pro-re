/* Bluetooth LE test build (G7_BLE=1, notes/29): the controller also shows
 * up as a BLE HID gamepad (HOGP) next to the Classic link.  Off unless CDC
 * `ble start` runs; the G7_BLE=0 image has none of this. */
#ifndef G7_BLE_H
#define G7_BLE_H

#include <stdint.h>

struct g7_ble_stat {
    uint32_t connects, disconnects, updates;
    uint16_t interval;   /* x 1.25 ms, as granted by the host */
    uint16_t latency;
    uint16_t timeout;    /* x 10 ms */
    uint8_t encrypted;
    uint32_t sent, refused;   /* gamepad reports handed to / refused by ATT */
};
extern struct g7_ble_stat g7_ble_stat;

/* g7_bt.c */
void g7_ble_before_btstack_init(void);  /* LE address, report map, PnP ID */
int g7_ble_console_cmd(const char *cmd); /* `ble ...`; 1 when handled */
int g7_ble_connected(void);
/* One gamepad report (RID + payload, g7_hid_gamepad_report_xb layout);
 * 0 = handed to ATT. */
int g7_ble_send_gamepad(const uint8_t *rpt, uint16_t len);
int g7_ble_conn_request(uint16_t min, uint16_t max, uint16_t latency, uint16_t timeout);
void g7_ble_table_set(uint16_t min, uint16_t max, uint16_t latency, uint16_t timeout);
void g7_ble_info_log(void);

#endif /* G7_BLE_H */
