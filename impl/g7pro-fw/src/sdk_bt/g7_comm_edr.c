/* Bluetooth Classic (EDR) application glue for the G7 Pro (Stage-2).
 *
 * Adapted from fw-AC63_BT_SDK apps/hid/modules/bt/app_comm_edr.c
 * (Apache-2.0, JieLi).  Classic-only (no BLE/HFP/MAP/audio/rcsp/charge),
 * device-initiated sniff disabled, no SDK logging, and ASSERTs replaced
 * with safe bounds checks.
 */
#include "system/includes.h"
#include "app_config.h"
#include "os/os_api.h"
#include "btcontroller_config.h"
#include "btctrler/btctrler_task.h"
#include "btstack/avctp_user.h"
#include "btstack/bluetooth.h"
#include "btstack/btstack_task.h"
#include "bt_common.h"
#include "edr_hid_user.h"
#include "app_comm_bt.h"

#if !TCFG_USER_EDR_ENABLE && (USER_SUPPORT_PROFILE_HID)
#error "need disable USER_SUPPORT_PROFILE_XXX!!!!!!"
#endif

#if TCFG_USER_EDR_ENABLE

#define SNIFF_ENABLE                  0 /* reports continuously: no device-initiated sniff */

static const edr_sniff_par_t edr_default_sniff_param = {
    .sniff_mode = SNIFF_MODE_DEF,
    .cnt_time = 1,
    .max_interval_slots = 800,
    .min_interval_slots = 100,
    .attempt_slots = 4,
    .timeout_slots = 1,
    .check_timer_period = 1000,
};

static u8 sniff_ready_status = 0; /* 0:sniff_ready 1:sniff_not_ready */
static int sniff_timer = 0;
static const edr_sniff_par_t *sniff_param_info;
static u8 edr_remote_address[6];
static u16 negotiation_sniff_interval_offset = 0;
extern int edr_hid_timer_handle;

#define SNIFF_SLOT_STEP 6
#define SNIFF_PARAM_COUNT 3

static const edr_sniff_par_t *g7_sniff_param(void)
{
    return sniff_param_info ? sniff_param_info : &edr_default_sniff_param;
}

void bt_sniff_param_hook(u8 *addr, u16 t_sniff)
{
    (void)addr;
    (void)t_sniff;
}

void __attribute__((weak)) sniff_negotiation_hook(u16 *T_sniff, u16 *attemp, u16 *timeout, u8 negotiation)
{
    static u8 negotiation_count;
    const edr_sniff_par_t *p = g7_sniff_param();
    if (p->sniff_mode == SNIFF_MODE_ANCHOR) {
        if (negotiation == 1) {
            negotiation_count++;
        }
        if (negotiation_count > SNIFF_PARAM_COUNT) {
            negotiation_count = 0;
            return;
        }
        negotiation_sniff_interval_offset += negotiation_count * SNIFF_SLOT_STEP;
    }
    *T_sniff = p->max_interval_slots + negotiation_sniff_interval_offset;
    *attemp = p->attempt_slots;
    *timeout = p->timeout_slots;
}

u16 get_app_sniff_interval(void)
{
    const edr_sniff_par_t *p = g7_sniff_param();
    return (p->max_interval_slots + negotiation_sniff_interval_offset) * 5 / 8; /* ms */
}

void btstack_edr_start_before_init(const edr_init_cfg_t *cfg, int param)
{
    (void)param;
    if (!cfg) {
        return;
    }

    sniff_param_info = cfg->sniff_param;
    if (!sniff_param_info) {
        sniff_param_info = &edr_default_sniff_param;
    }

    __set_user_ctrl_conn_num(1);
    __bt_set_update_battery_time(0);

    /* Reconnect search time (ms, u16). */
    __set_page_timeout_value(cfg->page_timeout);

    /* Reconnect timeout parameter (ms), host role. */
    __set_super_timeout_value(cfg->super_timeout);

#if (USER_SUPPORT_PROFILE_HID == 1)
    user_hid_set_icon(cfg->class_type);
    user_hid_set_ReportMap((u8 *)cfg->report_map, cfg->report_map_size);
    user_hid_init(NULL);
#else
    __change_hci_class_type(cfg->class_type);
#endif

    __set_simple_pair_param(cfg->io_capabilities, cfg->oob_data, cfg->authentication_req);
    __set_simple_pair_flag(!cfg->passkey_enable);
}

void btstack_edr_start_after_init(int param)
{
    const edr_sniff_par_t *p = g7_sniff_param();
    (void)param;
    if (sniff_support_reset_anchor_point) {
        lmp_sniff_t_slot_attemp_reset(p->max_interval_slots, p->attempt_slots);
    }

#if SNIFF_ENABLE
    sys_auto_sniff_controle(1, NULL);
#endif
}

void btstack_edr_exit(int param)
{
    (void)param;
    bt_wait_phone_connect_control_ext(0, 0);
#if (USER_SUPPORT_PROFILE_HID == 1)
    user_hid_exit();
#endif
    btstack_exit();
}

/* Common connection-status events. */
int bt_comm_edr_status_event_handler(struct bt_event *bt)
{
    switch (bt->event) {
    case BT_STATUS_INIT_OK:
        btstack_edr_start_after_init(0);
        break;

    case BT_STATUS_SECOND_CONNECTED:
    case BT_STATUS_FIRST_CONNECTED:
        memcpy(edr_remote_address, bt->args, 6);
        break;

    case BT_STATUS_FIRST_DISCONNECT:
    case BT_STATUS_SECOND_DISCONNECT:
        negotiation_sniff_interval_offset = 0;
        break;

    case BT_STATUS_SNIFF_STATE_UPDATE:
        if (bt->value == 0) {
            sys_auto_sniff_controle(1, bt->args);
        } else {
            sys_auto_sniff_controle(0, bt->args);
            if (edr_hid_timer_handle) {
                sys_s_hi_timer_modify(edr_hid_timer_handle, (u32)(get_app_sniff_interval()));
            }
        }
        break;

    default:
        break;
    }
    return 0;
}

int bt_comm_edr_sniff_clean(void)
{
    const edr_sniff_par_t *p = g7_sniff_param();
    if (p->sniff_mode == SNIFF_MODE_DEF) {
        sniff_ready_status = 1;
        if (sniff_timer) {
            user_send_cmd_prepare(USER_CTRL_ALL_SNIFF_EXIT, 0, NULL);
            return 0;
        }
    }
    return 1;
}

static void bt_check_enter_sniff(void)
{
    struct sniff_ctrl_config_t sniff_ctrl_config;
    u8 addr[12];
    u8 conn_cnt = 0;
    u8 i = 0;
    const edr_sniff_par_t *p = g7_sniff_param();

    if (sniff_ready_status) {
        sniff_ready_status = 0;
        return;
    }

    conn_cnt = bt_api_enter_sniff_status_check(p->cnt_time, addr);
    if (conn_cnt > 2) {
        conn_cnt = 2;
    }

    for (i = 0; i < conn_cnt; i++) {
        sniff_ctrl_config.sniff_max_interval = p->max_interval_slots;
        sniff_ctrl_config.sniff_mix_interval = p->min_interval_slots;
        sniff_ctrl_config.sniff_attemp = p->attempt_slots;
        sniff_ctrl_config.sniff_timeout  = p->timeout_slots;
        memcpy(sniff_ctrl_config.sniff_addr, addr + i * 6, 6);
        user_send_cmd_prepare(USER_CTRL_SNIFF_IN, sizeof(struct sniff_ctrl_config_t),
                              (u8 *)&sniff_ctrl_config);
    }
}

void sys_auto_sniff_controle(u8 enable, u8 *addr)
{
#if SNIFF_ENABLE
    static u8 enable_state = -1;
    const edr_sniff_par_t *p = g7_sniff_param();

    if (enable_state == enable) {
        return;
    }
    enable_state = enable;

    if (addr) {
        if (bt_api_conn_mode_check(enable, addr) == 0) {
            return;
        }
    }

    if (enable) {
        if (addr) {
            user_cmd_timer_init();
        }
        if (sniff_timer == 0) {
            sniff_timer = sys_timer_add(NULL, bt_check_enter_sniff, p->check_timer_period);
        }
    } else {
        if (addr) {
            remove_user_cmd_timer();
        }
        if (sniff_timer) {
            sys_timeout_del(sniff_timer);
            sniff_timer = 0;
        }
    }
#else
    (void)enable;
    (void)addr;
#endif
}

void bt_wait_phone_connect_control_ext(u8 inquiry_en, u8 page_scan_en)
{
    if (inquiry_en) {
        user_send_cmd_prepare(USER_CTRL_WRITE_SCAN_ENABLE, 0, NULL);
    } else {
        user_send_cmd_prepare(USER_CTRL_WRITE_SCAN_DISABLE, 0, NULL);
    }

    if (page_scan_en) {
        user_send_cmd_prepare(USER_CTRL_WRITE_CONN_ENABLE, 0, NULL);
    } else {
        user_send_cmd_prepare(USER_CTRL_WRITE_CONN_DISABLE, 0, NULL);
    }
}

void bt_wait_phone_connect_control(u8 enable)
{
    bt_wait_phone_connect_control_ext(enable, enable);
}

static void bt_send_pair(u8 en)
{
    user_send_cmd_prepare(USER_CTRL_PAIR, 1, &en);
}

static void bt_hci_event_connection(struct bt_event *bt)
{
    (void)bt;
    bt_wait_phone_connect_control_ext(0, 0);
}

static void bt_hci_event_disconnect(struct bt_event *bt)
{
    (void)bt;
    bt_wait_phone_connect_control_ext(1, 1);
}

static void bt_hci_event_linkkey_missing(struct bt_event *bt)
{
    (void)bt;
    bt_wait_phone_connect_control_ext(1, 1);
}

static void bt_hci_event_page_timeout(struct bt_event *bt)
{
    (void)bt;
    bt_wait_phone_connect_control_ext(1, 1);
}

static void bt_hci_event_connection_timeout(struct bt_event *bt)
{
    (void)bt;
    if (!bt_connect_phone_back_start()) {
        bt_wait_phone_connect_control_ext(1, 1);
    }
}

static void bt_hci_event_connection_exist(struct bt_event *bt)
{
    (void)bt;
    bt_wait_phone_connect_control_ext(1, 1);
}

int bt_comm_edr_hci_event_handler(struct bt_event *bt)
{
    if (bt->event == HCI_EVENT_VENDOR_REMOTE_TEST) {
        if (bt->value == VENDOR_TEST_DISCONNECTED) {
            set_remote_test_flag(0);
            cpu_reset();
        }
        return 0;
    }

    switch (bt->event) {
    case HCI_EVENT_INQUIRY_COMPLETE:
        break;
    case HCI_EVENT_USER_CONFIRMATION_REQUEST:
        /* Accept the pairing confirmation. */
        bt_send_pair(1);
        break;
    case HCI_EVENT_USER_PASSKEY_REQUEST:
        break;
    case HCI_EVENT_USER_PRESSKEY_NOTIFICATION:
        break;
    case HCI_EVENT_PIN_CODE_REQUEST:
        bt_send_pair(1);
        break;

    case HCI_EVENT_VENDOR_NO_RECONN_ADDR:
        bt_hci_event_disconnect(bt);
        break;

    case HCI_EVENT_DISCONNECTION_COMPLETE:
        bt_hci_event_disconnect(bt);
        break;

    case BTSTACK_EVENT_HCI_CONNECTIONS_DELETE:
    case HCI_EVENT_CONNECTION_COMPLETE:
        switch (bt->value) {
        case ERROR_CODE_SUCCESS:
            bt_hci_event_connection(bt);
            break;
        case ERROR_CODE_PIN_OR_KEY_MISSING:
            bt_hci_event_linkkey_missing(bt);
            /* fall through */
        case ERROR_CODE_SYNCHRONOUS_CONNECTION_LIMIT_TO_A_DEVICE_EXCEEDED:
        case ERROR_CODE_CONNECTION_REJECTED_DUE_TO_LIMITED_RESOURCES:
        case ERROR_CODE_CONNECTION_REJECTED_DUE_TO_UNACCEPTABLE_BD_ADDR:
        case ERROR_CODE_CONNECTION_ACCEPT_TIMEOUT_EXCEEDED:
        case ERROR_CODE_REMOTE_USER_TERMINATED_CONNECTION:
        case ERROR_CODE_CONNECTION_TERMINATED_BY_LOCAL_HOST:
        case ERROR_CODE_AUTHENTICATION_FAILURE:
        case CUSTOM_BB_AUTO_CANCEL_PAGE:
            bt_hci_event_disconnect(bt);
            break;

        case ERROR_CODE_PAGE_TIMEOUT:
            bt_hci_event_page_timeout(bt);
            break;

        case ERROR_CODE_CONNECTION_TIMEOUT:
            bt_hci_event_connection_timeout(bt);
            break;

        case ERROR_CODE_ACL_CONNECTION_ALREADY_EXISTS:
            bt_hci_event_connection_exist(bt);
            break;
        default:
            break;
        }
        break;
    default:
        break;
    }
    return 0;
}

int bt_connect_phone_back_start(void)
{
    if (connect_last_device_from_vm()) {
        return 1;
    }
    return 0;
}

void bt_comm_edr_get_remote_address(bd_addr_t address)
{
    memcpy(address, edr_remote_address, 6);
}

void bt_comm_edr_mode_enable(u8 enable)
{
    static u8 edr_cfg_en = 1;
    if (edr_cfg_en == enable) {
        return;
    }

    edr_cfg_en = enable;

    if (enable) {
        btctrler_task_init_bredr();
#if (USER_SUPPORT_PROFILE_HID == 1)
        user_hid_enable(1);
#endif
        sys_auto_sniff_controle(1, NULL);
    } else {
#if (USER_SUPPORT_PROFILE_HID == 1)
        user_hid_enable(0);
#endif
        bt_wait_phone_connect_control(0);
        sys_auto_sniff_controle(0, NULL);
        btctrler_task_close_bredr();
    }
}

#endif
