/* Bluetooth Classic SDP profile configuration for the G7 Pro.
 *
 * Adapted from fw-AC63_BT_SDK apps/hid/config/lib_profile_config.c
 * (Apache-2.0, JieLi).  Stage-2 is Classic BT only (BLE off), so this file
 * provides the classic stack configuration, HID/PNP SDP records, the
 * writable device identity and the btstack pool buffers with the
 * CONFIG_TRANSFER_ENABLE sizes (672/692/70).
 */
#include "system/includes.h"
#include "app_config.h"
#include "btcontroller_config.h"
#include "btstack/bt_profile_config.h"
#include "bt_common.h"
#include "btstack/avctp_user.h"

typedef struct {
    void *offset_item;
    u32        service_record_handle;
    u8         *service_record;
} service_record_item_t;

extern service_record_item_t  sdp_record_item_begin[];
extern service_record_item_t  sdp_record_item_end[];

#define SDP_RECORD_HANDLER_REGISTER(handler) \
	const service_record_item_t  handler \
		sec(.sdp_record_item)

#if TCFG_USER_EDR_ENABLE && TCFG_USER_BLE_ENABLE
/* LE test build (G7_BLE=1, notes/29): without BT_BTSTACK_LE the library's
 * btstack_bredr_le_init() skips the LE run loop and ble_profile_init(), so the
 * GATT server stays BLE_ST_NULL and never advertises. */
const int config_stack_modules = BT_BTSTACK_LE | BT_BTSTACK_CLASSIC;
#elif TCFG_USER_EDR_ENABLE
const int config_stack_modules = BT_BTSTACK_CLASSIC;
#else
const int config_stack_modules = 0;
#endif

/* Product identity defaults (overridden at runtime by g7_sdp_set_identity). */
#define PNP_VID_SOURCE   0x02
#define PNP_VID          0x3537
#define PNP_PID          0x1022
#define PNP_PID_VERSION  0x0255

/* Writable so g7_sdp_set_identity() can patch the Device ID attributes
 * (0x0201 VID, 0x0202 PID, 0x0203 version) before the stack builds the
 * service records. */
static u8 sdp_pnp_service_data_hid[] = {
    0x36, 0x00, 0xA1, 0x09, 0x00, 0x00, 0x0A, 0x00, 0x01, 0x00, 0x01, 0x09, 0x00, 0x01, 0x35, 0x03,
    0x19, 0x12, 0x00, 0x09, 0x00, 0x04, 0x35, 0x0D, 0x35, 0x06, 0x19, 0x01, 0x00, 0x09, 0x00, 0x01,
    0x35, 0x03, 0x19, 0x00, 0x01, 0x09, 0x00, 0x06, 0x35, 0x09, 0x09, 0x65, 0x6E, 0x09, 0x00, 0x6A,
    0x09, 0x01, 0x00, 0x09, 0x00, 0x09, 0x35, 0x08, 0x35, 0x06, 0x19, 0x12, 0x00, 0x09, 0x01, 0x00,
    0x09, 0x01, 0x00, 0x25, 0x2F, 0x42, 0x72, 0x6F, 0x61, 0x64, 0x63, 0x6F, 0x6D, 0x20, 0x42, 0x6C,
    0x75, 0x65, 0x74, 0x6F, 0x6F, 0x74, 0x68, 0x20, 0x57, 0x69, 0x72, 0x65, 0x6C, 0x65, 0x73, 0x73,
    0x20, 0x4B, 0x65, 0x79, 0x62, 0x6F, 0x61, 0x72, 0x64, 0x20, 0x50, 0x6E, 0x50, 0x20, 0x53, 0x65,
    0x72, 0x76, 0x65, 0x72, 0x09, 0x01, 0x01, 0x25, 0x08, 0x4B, 0x65, 0x79, 0x62, 0x6F, 0x61, 0x72,
    0x64, 0x09, 0x02, 0x00, 0x09, 0x01, 0x03, 0x09, 0x02, 0x01, 0x09, PNP_VID >> 8, PNP_VID & 0xFF, 0x09, 0x02, 0x02,
    0x09, PNP_PID >> 8, PNP_PID & 0xFF, 0x09, 0x02, 0x03, 0x09, PNP_PID_VERSION >> 8, PNP_PID_VERSION & 0xFF, 0x09, 0x02, 0x04, 0x28, 0x01, 0x09, 0x02,
    0x05, 0x09, PNP_VID_SOURCE >> 8, PNP_VID_SOURCE & 0xFF, 0x00, 0x00, 0x00
};

/* Writable so g7_sdp_set_identity() can update the private VID/PID/version
 * and service name before hid_sdp_init() hands it to the stack. */
static hid_sdp_info_t hid_sdp_info_config = {
    .vid_private = PNP_VID,
    .pid_private = PNP_PID,
    .ver_private = PNP_PID_VERSION,

    .sub_class           = 0x08,
    .country_code        = 0x21,
    .virtual_cable       = 0x01,
    .reconnect_initiate  = 0x01,
    .sdp_disable         = 0x00,
    .battery_power       = 0x01,
    .remote_wake         = 0x01,
    .normally_connectable = 0x01,
    .boot_device         = 0x01,
    .version             = 0x0100,
    .parser_version      = 0x0111,
    .profile_version     = 0x0100,
    .supervision_timeout = 0x1f40,
    .language            = 0x0409,
    .bt_string_offset    = 0x0100,
    .descriptor_len      = 0,
    .descriptor          = NULL,
    .service_name        = "GameSir G7 Pro",
    .service_description = "Gamepad",
    .provide_name        = "GameSir",
    .sdp_request_respone_callback = NULL,
    .extra_buf           = NULL,
    .extra_len           = 0,
};

void g7_sdp_set_identity(u16 vid_source, u16 vid, u16 pid, u16 version, const char *name)
{
    hid_sdp_info_config.vid_private = vid;
    hid_sdp_info_config.pid_private = pid;
    hid_sdp_info_config.ver_private = version;
    hid_sdp_info_config.service_name = (char *)name;

    /* Device ID record: the u16 after attributes 0x0201 VID, 0x0202 PID,
     * 0x0203 version and 0x0205 VID source (1 Bluetooth SIG, 2 USB-IF). */
    u8 *p = sdp_pnp_service_data_hid;
    for (int i = 0; i + 5 < (int)sizeof(sdp_pnp_service_data_hid); i++) {
        if (p[i] == 0x09 && p[i + 1] == 0x02 &&
            ((p[i + 2] >= 1 && p[i + 2] <= 3) || p[i + 2] == 5) && p[i + 3] == 0x09) {
            u16 v = p[i + 2] == 1 ? vid : p[i + 2] == 2 ? pid :
                    p[i + 2] == 3 ? version : vid_source;
            p[i + 4] = (u8)(v >> 8);
            p[i + 5] = (u8)(v & 0xFF);
        }
    }
}

#define NEW_SDP_PNP_DATA_VER     1

#if (USER_SUPPORT_PROFILE_HID == 1)
u8 sdp_make_pnp_service_data[0x60];
SDP_RECORD_HANDLER_REGISTER(pnp_sdp_record_item) = {
#if NEW_SDP_PNP_DATA_VER
    .service_record = (u8 *)sdp_pnp_service_data_hid,
#else
    .service_record = (u8 *)sdp_make_pnp_service_data,
#endif
    .service_record_handle = 0x1000A,
};
#endif

#if (USER_SUPPORT_PROFILE_HID == 1)
u8 hid_profile_support = 1;
u8 sdp_make_hid_service_data[0x300];
SDP_RECORD_HANDLER_REGISTER(hid_sdp_record_item) = {
    .service_record = (u8 *)sdp_make_hid_service_data,
    .service_record_handle = 0x00010006,
};
#endif

const u8 more_hfp_cmd_support = 0;

void hid_sdp_init(const u8 *hid_descriptor, u16 size)
{
#if (USER_SUPPORT_PROFILE_HID == 1)
    sdp_diy_set_config_hid_info(&hid_sdp_info_config);
    (void)sdp_create_diy_hid_service(sdp_make_hid_service_data,
                                     sizeof(sdp_make_hid_service_data),
                                     hid_descriptor, size);
#else
    (void)hid_descriptor;
    (void)size;
#endif
}

/* Once set to 2 the stack keeps the HID connection up by default. */
const u8 hid_conn_depend_on_dev_company = 2;
const u8 sdp_get_remote_pnp_info = 0;

#if (TCFG_USER_EDR_ENABLE)
#if (defined CONFIG_TRANSFER_ENABLE)
u8 app_bredr_pool[672] sec(.btstack_pool) ALIGNED(4);
u8 app_bredr_profile[692] sec(.btstack_pool) ALIGNED(4);
#else
u8 app_bredr_pool[1468] sec(.btstack_pool) ALIGNED(4);
u8 app_bredr_profile[1048] sec(.btstack_pool) ALIGNED(4);
#endif
#else
u8 app_bredr_pool[0] sec(.btstack_pool) ALIGNED(4);
u8 app_bredr_profile[0] sec(.btstack_pool) ALIGNED(4);
#endif

#if (TCFG_USER_EDR_ENABLE || TCFG_USER_BLE_ENABLE)
u8 app_l2cap_pool[70] sec(.btstack_pool) ALIGNED(4);
#else
u8 app_l2cap_pool[0] sec(.btstack_pool) ALIGNED(4);
#endif

u8 *get_bredr_pool_addr(void)
{
    if (STACK_MODULES_IS_SUPPORT(BT_BTSTACK_CLASSIC)) {
        u16 len = get_bredr_pool_len();
        if (len > sizeof(app_bredr_pool)) {
            return NULL;
        }
        return &app_bredr_pool[0];
    }
    return NULL;
}

u8 *get_le_pool_addr(void)
{
#if (TCFG_USER_BLE_ENABLE)
    if (STACK_MODULES_IS_SUPPORT(BT_BTSTACK_LE)) {
        return &app_le_pool[0];
    }
#endif
    return NULL;
}

u8 *get_l2cap_stack_addr(void)
{
    if (STACK_MODULES_IS_SUPPORT(BT_BTSTACK_CLASSIC) ||
        STACK_MODULES_IS_SUPPORT(BT_BTSTACK_LE)) {
        u16 len = get_l2cap_stack_len();
        if (len > sizeof(app_l2cap_pool)) {
            return NULL;
        }
        return &app_l2cap_pool[0];
    }
    return NULL;
}

u8 *get_profile_pool_addr(void)
{
    if (STACK_MODULES_IS_SUPPORT(BT_BTSTACK_CLASSIC)) {
        u16 len = get_profile_pool_len();
        if (len > sizeof(app_bredr_profile)) {
            return NULL;
        }
        return &app_bredr_profile[0];
    }
    return NULL;
}

const u8 a2dp_mutual_support = 0;
const u8 more_addr_reconnect_support = 0;
const u8 more_avctp_cmd_support = 0;
const u8 hci_inquiry_support = 0;
const u8 btstack_emitter_support = 0;
const u8 adt_profile_support = 0;
const u8 pbg_support_enable = 0;
