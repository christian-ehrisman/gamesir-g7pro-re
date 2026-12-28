/* Classic Bluetooth HID user transport for the G7 Pro (Stage-2).
 *
 * Adapted from fw-AC63_BT_SDK apps/hid/modules/bt/edr_hid_user.c
 * (Apache-2.0, JieLi).  Changed for the G7 Pro:
 *   - send buffer sized for the 80-byte unified reports (type + ID + data),
 *     queue of 4 reports;
 *   - no SDK logging/putchar/put_buf;
 *   - export g7_hid_send_err / g7_hid_send_errs for the transport counters;
 *   - RID-aware GET_REPORT replies sized to the unified descriptor;
 *   - edr_hid_send_unstick() so the app-side safety net can clear busy.
 */
#include "app_config.h"
#include "system/includes.h"
#include "string.h"
#include "circular_buf.h"
#include "bt_common.h"
#include "btstack/avctp_user.h"
#include "edr_hid_user.h"
#include "standard_hid.h"
#include "app_comm_bt.h"

#if TCFG_USER_EDR_ENABLE && (USER_SUPPORT_PROFILE_HID == 1)

/*message type*/   /*hex*/  /*sent by*/
#define HID_HANDSHAKE       0x00     /*Device*/
#define HID_CONTROL         0x10     /*Device&host*/
#define HID_GET_REPORT      0x40     /*host*/
#define HID_SET_REPORT      0x50     /*host*/
#define HID_GET_PROTOCOL    0x60     /*host*/
#define HID_SET_PROTOCOL    0x70     /*host*/
#define HID_GET_IDLE        0x80     /*host DEPRECATED*/
#define HID_SET_IDLE        0x90     /*host DEPRECATED*/
#define HID_DATA            0xA0     /*Device&host*/
#define HID_DATC            0xB0     /*Device&host  DEPRECATED*/

/*DATA*/
#define DATA_OTHER       0x00
#define DATA_INPUT       0x01
#define DATA_OUTPUT      0x02
#define DATA_FEATURE     0x03

static  u8 *report_map;
static  u16 report_map_size;
#define HID_REPORT_MAP_DATA    report_map
#define HID_REPORT_MAP_SIZE    report_map_size

static void (*user_hid_send_wakeup)(void) = NULL;
static u16 hid_channel;      /* interrupt channel */
static u16 hid_ctrl_channel; /* control channel */
static volatile u8 hid_run = 0;
static volatile u8 is_hid_active = 0;
int hid_timer_id = 0;

int edr_hid_timer_handle = 0;

/* type + report ID + up to 80 bytes of report payload */
#define HID_SEND_MAX_SIZE   (2 + 80)
static volatile u8  bt_send_busy = 0;
void (*user_led_status_callback)(u8 *buffer, u16 size) = NULL;

#define HID_TMP_BUFSIZE  ((2 + HID_SEND_MAX_SIZE) * 4)
#define cbuf_get_space(a) (a)->total_len
static cbuffer_t user_send_cbuf;
static u8 hid_tmp_buffer[HID_TMP_BUFSIZE];

/* Send-path diagnostics for g7_bt.c. */
volatile int g7_hid_send_err;
volatile u32 g7_hid_send_errs;

extern void hid_diy_regiest_callback(void *cb, void *interrupt_cb);
extern void hid_sdp_init(const u8 *hid_descriptor, u16 size);
extern uint16_t little_endian_read_16(const uint8_t *buffer, int pos);

typedef struct {
    u8 report_type;
    u8 report_id;
    u8 data[HID_SEND_MAX_SIZE - 2];
} hid_data_info_t;

static void edr_bt_evnet_post(u32 arg_type, u8 priv_event, u8 *args, u32 value)
{
    struct sys_event e;
    e.type = SYS_BT_EVENT;
    e.arg  = (void *)arg_type;
    e.u.bt.event = priv_event;
    if (args) {
        memcpy(e.u.bt.args, args, 7);
    }
    e.u.bt.value = value;
    sys_event_notify(&e);
}

void sdp_callback_remote_type(u8 remote_type)
{
    edr_bt_evnet_post(SYS_BT_EVENT_FORM_COMMON, COMMON_EVENT_EDR_REMOTE_TYPE,
                      NULL, remote_type);
}

static u16 user_data_read_sub(u8 *buf, u16 buf_size)
{
    u16 ret_len;
    if (0 == cbuf_get_data_size(&user_send_cbuf)) {
        return 0;
    }

    OS_ENTER_CRITICAL();
    cbuf_read(&user_send_cbuf, &ret_len, 2);
    if (ret_len && ret_len <= buf_size) {
        cbuf_read(&user_send_cbuf, buf, ret_len);
    }
    OS_EXIT_CRITICAL();

    return ret_len;
}

static void user_data_try_send(void)
{
    u16 send_len;

    if (bt_send_busy) {
        return;
    }
    bt_send_busy = 1; /* hold until the stack's send-done */

    u8 tmp_send_buf[HID_SEND_MAX_SIZE];

    send_len = user_data_read_sub(tmp_send_buf, HID_SEND_MAX_SIZE);

    if (send_len) {
        if (user_hid_send_data(tmp_send_buf, send_len)) {
            bt_send_busy = 0;
        }
    } else {
        /* nothing to send */
        bt_send_busy = 0;
    }
}

static u32 user_data_write_sub(u8 *data, u16 len)
{
    u16 wlen = 0;

    u16 buf_space = cbuf_get_space(&user_send_cbuf) - cbuf_get_data_size(&user_send_cbuf);
    if (len + 2 > buf_space) {
        return 0;
    }

    OS_ENTER_CRITICAL();
    wlen = cbuf_write(&user_send_cbuf, &len, 2);
    wlen += cbuf_write(&user_send_cbuf, data, len);
    OS_EXIT_CRITICAL();

    user_data_try_send();
    return wlen;
}

void user_hid_set_icon(u32 class_type)
{
    __change_hci_class_type(class_type);
}

void user_hid_set_ReportMap(u8 *map, u16 size)
{
    report_map = map;
    report_map_size = size;

    if (hid_run) {
        hid_sdp_init(HID_REPORT_MAP_DATA, HID_REPORT_MAP_SIZE);
    }
}

static u8 user_hid_idle_query(void)
{
    return !is_hid_active;
}

REGISTER_LP_TARGET(hid_user_target) = {
    .name = "hid_user",
    .is_idle = user_hid_idle_query,
};

static void user_hid_send_ok_callback(void)
{
    bt_send_busy = 0;

    if (user_hid_send_wakeup) {
        user_hid_send_wakeup();
    }

    user_data_try_send();
}

void user_hid_regiser_wakeup_send(void *cbk)
{
    user_hid_send_wakeup = cbk;
}

void user_hid_disconnect(void)
{
    if (hid_channel) {
        user_send_cmd_prepare(USER_CTRL_HID_DISCONNECT, 0, NULL);
    }
}

int user_hid_send_data(u8 *buf, u32 len)
{
    int ret;
    hid_s_param_t s_par;
    if (!hid_channel) {
        return -1;
    }

    s_par.chl_id = hid_channel;
    s_par.data_len = len;
    s_par.data_ptr = buf;

    ret = user_send_cmd_prepare(USER_CTRL_HID_SEND_DATA, sizeof(hid_s_param_t), (u8 *)&s_par);

    if (ret) {
        g7_hid_send_err = ret;
        g7_hid_send_errs++;
    }
    return ret;
}

static void user_hid_msg_handler(u32 msg, u8 *packet, u32 packet_size)
{
    switch (msg) {
    case 1: {
        hid_ctrl_channel = little_endian_read_16(packet, 0);
        hid_channel = little_endian_read_16(packet, 2);
        bt_send_busy = 0;
        cbuf_init(&user_send_cbuf, hid_tmp_buffer, HID_TMP_BUFSIZE);
    }
    break;

    case 2:
        hid_channel = 0;
        hid_ctrl_channel = 0;
        bt_send_busy = 0;
        cbuf_init(&user_send_cbuf, hid_tmp_buffer, HID_TMP_BUFSIZE);
        break;

    case 3:
        if (hid_channel == little_endian_read_16(packet, 0) ||
            hid_ctrl_channel == little_endian_read_16(packet, 0)) {
            user_hid_send_ok_callback();
        }
        break;

    default:
        break;
    }
}

void user_hid_init(void (*user_hid_output_handler)(u8 *packet, u16 size, u16 channel))
{
    hid_channel = 0;
    hid_ctrl_channel = 0;
    hid_diy_regiest_callback(user_hid_msg_handler, user_hid_output_handler);

    if (!hid_run) {
        hid_sdp_init(HID_REPORT_MAP_DATA, HID_REPORT_MAP_SIZE);
        cbuf_init(&user_send_cbuf, hid_tmp_buffer, HID_TMP_BUFSIZE);
        hid_run = 1;
    }
}

void user_hid_exit(void)
{
    if (hid_run) {
        if (hid_timer_id) {
            user_hid_disconnect();
            sys_s_hi_timer_del(hid_timer_id);
            hid_timer_id = 0;
        }

        if (edr_hid_timer_handle) {
            sys_s_hi_timer_del(edr_hid_timer_handle);
            edr_hid_timer_handle = 0;
        }
        hid_run = 0;
    }
}

void user_hid_enable(u8 en)
{
    if (!en) {
        user_hid_disconnect();
    }
}

int edr_hid_data_send_ext(u8 report_type, u8 report_id, u8 *data, u16 len)
{
    if (!hid_channel) {
        return 1;
    }

    if (len > HID_SEND_MAX_SIZE - 2) {
        return 2;
    }

    bt_comm_edr_sniff_clean();

    hid_data_info_t data_info;
    data_info.report_type = report_type;
    data_info.report_id = report_id;
    memcpy(data_info.data, data, len);

    if (!user_data_write_sub((u8 *)&data_info, 2 + len)) {
        return 3;
    }

    return 0;
}

int edr_hid_data_send(u8 report_id, u8 *data, u16 len)
{
    return edr_hid_data_send_ext(HID_DATA | DATA_INPUT, report_id, data, len);
}

int edr_hid_is_connected(void)
{
    return hid_channel;
}

int edr_hid_is_busy(void)
{
    return bt_send_busy;
}

void edr_hid_send_unstick(void)
{
    bt_send_busy = 0;
}

extern u32 lmp_private_get_tx_remain_buffer();
int edr_hid_tx_buff_is_ok(void)
{
    if (lmp_private_get_tx_remain_buffer() < 0x300) {
        return 0;
    }
    return 1;
}

/* GET_REPORT on the HID control channel: answer with the current (zeroed)
 * state of the requested unified report ID. */
/* Bisect #14 probe: every control-channel packet the lib hands us:
 * {b0|b1<<8|b2<<16|b3<<24, size|ret<<16}. */
volatile u32 g7_ctrl_n;
volatile u32 g7_ctrl_ring[8][2];

static int g7_ctrl_parse(u16 channel, const u8 *packet, int size, int *respond_buf_ptr);

int hid_ctrl_data_parse_hook(u16 channel, const u8 *packet, int size, int *respond_buf_ptr)
{
    int r = g7_ctrl_parse(channel, packet, size, respond_buf_ptr);
    u32 w = 0;
    for (int i = 0; i < 4 && i < size; i++) {
        w |= (u32)packet[i] << (8 * i);
    }
    u32 k = g7_ctrl_n++ & 7u;
    g7_ctrl_ring[k][0] = w;
    g7_ctrl_ring[k][1] = ((u32)size & 0xffffu) | ((u32)r << 16);
    return r;
}

static int g7_ctrl_parse(u16 channel, const u8 *packet, int size, int *respond_buf_ptr)
{
    int respone_len = 0;
    static u8 hid_respone_buffer[16];
    (void)channel;
    if (size < 2) {
        return 0;
    }
    switch (packet[0] & 0xf0) {
    case HID_GET_REPORT:
        switch (packet[1]) {
        case 1:  /* gamepad: RID + 10-byte payload */
            respone_len = 12;
            break;
        case 2:  /* consumer: RID + 4-byte payload */
            respone_len = 6;
            break;
        case 3:  /* keyboard: RID + 12-byte payload */
            respone_len = 14;
            break;
        case 9:  /* mouse: RID + 7-byte payload */
            respone_len = 9;
            break;
        default:
            break;
        }
        if (respone_len) {
            memset(hid_respone_buffer, 0, sizeof(hid_respone_buffer));
            hid_respone_buffer[0] = HID_DATA | DATA_INPUT;
            hid_respone_buffer[1] = packet[1];
        }
        break;
    default:
        break;
    }
    if (respone_len) {
        *respond_buf_ptr = (int)hid_respone_buffer;
    }
    return respone_len;
}

#endif
