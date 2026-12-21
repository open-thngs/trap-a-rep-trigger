/*
 * BLE control, NimBLE peripheral "RepTrap".
 *
 * Service 0x7017
 *   0x7018 command (write, 1 byte): 0 trigger, 1 calibrate, 2 BLE off, 5 restart + setup, 6 walk test
 *   0x701C status  (read/notify):   [state, kind1, kind2, kind3, kind4,
 *                                    accepted u16 LE, rejected u16 LE, temp int8 (C),
 *                                    sensor events u32 LE, animals u32 LE, mode, active sensor mask]
 *   0x701E time    (read/write):    unix time (UTC) u32 LE, write sets the device clock
 *   0x701D config  (read/write):    sequence of [id, value_hi, value_lo] (u16 big endian)
 *                                    ids see config_table.c (0xA0..)
 */
#include "ble.h"

#include <string.h>
#include <sys/time.h>

#include "app.h"
#include "esp_log.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

static const char *TAG = "ble";
static const char *DEVICE_NAME = "RepTrap";

#define UUID_SVC 0x7017
#define UUID_CMD 0x7018
#define UUID_STATUS 0x701C
#define UUID_CONFIG 0x701D
#define UUID_TIME 0x701E

static uint8_t s_own_addr_type;
static uint16_t s_conn = BLE_HS_CONN_HANDLE_NONE;
static bool s_notify;
static uint16_t s_status_handle;
static volatile bool s_started;

static void advertise(void);

/* ---------------------------------------------------------------- characteristics */

static size_t build_status(uint8_t *b)
{
    app_status_t st;
    app_get_status(&st);
    b[0] = (uint8_t)st.state;
    for (int i = 0; i < BOARD_TOF_COUNT; i++) {
        b[1 + i] = (st.present_mask & (1u << i)) ? st.base[i].kind : 0;
    }
    uint16_t acc = (uint16_t)(st.accepted > 0xFFFF ? 0xFFFF : st.accepted);
    uint16_t rej = (uint16_t)(st.rejected > 0xFFFF ? 0xFFFF : st.rejected);
    b[5] = acc & 0xFF;
    b[6] = acc >> 8;
    b[7] = rej & 0xFF;
    b[8] = rej >> 8;
    b[9] = (uint8_t)(int8_t)st.temp_c;
    for (int i = 0; i < 4; i++) {
        b[10 + i] = (uint8_t)(st.counted >> (8 * i));
        b[14 + i] = (uint8_t)(st.animals >> (8 * i));
    }
    b[18] = st.mode;
    b[19] = st.active_mask;
    return 20; /* fits a notification with the default MTU (23 - 3) */
}

static int on_cmd(uint8_t op)
{
    app_cmd_t c = {0};
    switch (op) {
    case 0: c.id = APP_CMD_TRIGGER; break;
    case 1: c.id = APP_CMD_CALIBRATE; c.arg0 = 1; break;
    case 2: c.id = APP_CMD_BLE_STOP; break;
    case 5: c.id = APP_CMD_RESET; break;
    case 6: c.id = APP_CMD_WALKTEST; break;
    default: return BLE_ATT_ERR_VALUE_NOT_ALLOWED;
    }
    return app_command(&c, false) == ESP_OK ? 0 : BLE_ATT_ERR_UNLIKELY;
}

static int on_config_write(const uint8_t *b, size_t len)
{
    if (len == 0 || len % 3 != 0) {
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    }
    app_config_t cfg;
    app_get_config(&cfg);
    for (size_t i = 0; i < len; i += 3) {
        const cfg_desc_t *d = cfg_find_ble(b[i]);
        int32_t v = ((int32_t)b[i + 1] << 8) | b[i + 2];
        if (!d || v < d->min || v > d->max) {
            return BLE_ATT_ERR_VALUE_NOT_ALLOWED;
        }
    }
    for (size_t i = 0; i < len; i += 3) {
        const cfg_desc_t *d = cfg_find_ble(b[i]);
        app_cmd_t c = {.id = APP_CMD_CONFIG_SET, .arg0 = ((int32_t)b[i + 1] << 8) | b[i + 2]};
        strncpy(c.name, d->name, sizeof(c.name) - 1);
        if (app_command(&c, false) != ESP_OK) {
            return BLE_ATT_ERR_UNLIKELY;
        }
    }
    return 0;
}

static int access_cb(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    uint16_t uuid = ble_uuid_u16(ctxt->chr->uuid);
    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        if (uuid == UUID_STATUS) {
            uint8_t b[24];
            size_t n = build_status(b);
            return os_mbuf_append(ctxt->om, b, n) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
        }
        if (uuid == UUID_TIME) {
            struct timeval tv;
            gettimeofday(&tv, NULL);
            uint32_t t = (uint32_t)tv.tv_sec;
            uint8_t b[4] = {(uint8_t)t, (uint8_t)(t >> 8), (uint8_t)(t >> 16), (uint8_t)(t >> 24)};
            return os_mbuf_append(ctxt->om, b, sizeof(b)) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
        }
        if (uuid == UUID_CONFIG) {
            app_config_t cfg;
            app_get_config(&cfg);
            for (size_t i = 0; i < g_cfg_count; i++) {
                int32_t v = cfg_get(&cfg, &g_cfg_desc[i]);
                uint8_t t[3] = {g_cfg_desc[i].ble_id, (uint8_t)(v >> 8), (uint8_t)v};
                if (os_mbuf_append(ctxt->om, t, sizeof(t)) != 0) {
                    return BLE_ATT_ERR_INSUFFICIENT_RES;
                }
            }
            return 0;
        }
        return BLE_ATT_ERR_UNLIKELY;
    }
    if (ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR) {
        uint8_t b[96];
        uint16_t len = 0;
        if (ble_hs_mbuf_to_flat(ctxt->om, b, sizeof(b), &len) != 0) {
            return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        }
        if (uuid == UUID_CMD) {
            return len == 1 ? on_cmd(b[0]) : BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        }
        if (uuid == UUID_CONFIG) {
            return on_config_write(b, len);
        }
        if (uuid == UUID_TIME) {
            if (len != 4) {
                return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
            }
            app_cmd_t c = {.id = APP_CMD_TIME_SET,
                           .arg0 = (int32_t)((uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 |
                                             (uint32_t)b[3] << 24)};
            return app_command(&c, false) == ESP_OK ? 0 : BLE_ATT_ERR_UNLIKELY;
        }
    }
    return BLE_ATT_ERR_UNLIKELY;
}

static const struct ble_gatt_svc_def s_svcs[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = BLE_UUID16_DECLARE(UUID_SVC),
        .characteristics =
            (struct ble_gatt_chr_def[]){
                {.uuid = BLE_UUID16_DECLARE(UUID_CMD), .access_cb = access_cb, .flags = BLE_GATT_CHR_F_WRITE},
                {.uuid = BLE_UUID16_DECLARE(UUID_STATUS),
                 .access_cb = access_cb,
                 .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY,
                 .val_handle = &s_status_handle},
                {.uuid = BLE_UUID16_DECLARE(UUID_CONFIG),
                 .access_cb = access_cb,
                 .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_WRITE},
                {.uuid = BLE_UUID16_DECLARE(UUID_TIME),
                 .access_cb = access_cb,
                 .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_WRITE},
                {0},
            },
    },
    {0},
};

/* ---------------------------------------------------------------- GAP */

static int gap_event(struct ble_gap_event *ev, void *arg)
{
    switch (ev->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (ev->connect.status == 0) {
            s_conn = ev->connect.conn_handle;
            ESP_LOGI(TAG, "connected");
        } else {
            advertise();
        }
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        s_conn = BLE_HS_CONN_HANDLE_NONE;
        s_notify = false;
        ESP_LOGI(TAG, "disconnected");
        advertise();
        break;
    case BLE_GAP_EVENT_SUBSCRIBE:
        if (ev->subscribe.attr_handle == s_status_handle) {
            s_notify = ev->subscribe.cur_notify;
        }
        break;
    case BLE_GAP_EVENT_ADV_COMPLETE:
        advertise();
        break;
    default:
        break;
    }
    return 0;
}

static void advertise(void)
{
    struct ble_hs_adv_fields f = {0};
    f.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    f.name = (const uint8_t *)DEVICE_NAME;
    f.name_len = (uint8_t)strlen(DEVICE_NAME);
    f.name_is_complete = 1;
    static const ble_uuid16_t svc = BLE_UUID16_INIT(UUID_SVC);
    f.uuids16 = &svc;
    f.num_uuids16 = 1;
    f.uuids16_is_complete = 1;
    int rc = ble_gap_adv_set_fields(&f);
    if (rc != 0) {
        ESP_LOGE(TAG, "adv fields: %d", rc);
        return;
    }
    struct ble_gap_adv_params p = {0};
    p.conn_mode = BLE_GAP_CONN_MODE_UND;
    p.disc_mode = BLE_GAP_DISC_MODE_GEN;
    rc = ble_gap_adv_start(s_own_addr_type, NULL, BLE_HS_FOREVER, &p, gap_event, NULL);
    if (rc != 0 && rc != BLE_HS_EALREADY) {
        ESP_LOGE(TAG, "adv start: %d", rc);
    }
}

static void on_sync(void)
{
    ble_hs_util_ensure_addr(0);
    ble_hs_id_infer_auto(0, &s_own_addr_type);
    s_started = true;
    advertise();
}

static void on_reset(int reason)
{
    ESP_LOGW(TAG, "host reset: %d", reason);
}

static void host_task(void *param)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

/* ---------------------------------------------------------------- API */

esp_err_t ble_start(void)
{
    esp_err_t err = nimble_port_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nimble init: %s", esp_err_to_name(err));
        return err;
    }
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;
    ble_svc_gap_init();
    ble_svc_gatt_init();
    if (ble_gatts_count_cfg(s_svcs) != 0 || ble_gatts_add_svcs(s_svcs) != 0) {
        ESP_LOGE(TAG, "gatt setup failed");
        return ESP_FAIL;
    }
    ble_svc_gap_device_name_set(DEVICE_NAME);
    nimble_port_freertos_init(host_task);
    return ESP_OK;
}

bool ble_is_connected(void)
{
    return s_conn != BLE_HS_CONN_HANDLE_NONE;
}

void ble_notify_status(void)
{
    if (!s_started || !s_notify || s_conn == BLE_HS_CONN_HANDLE_NONE) {
        return;
    }
    uint8_t b[24];
    size_t n = build_status(b);
    struct os_mbuf *om = ble_hs_mbuf_from_flat(b, (uint16_t)n);
    if (om) {
        ble_gatts_notify_custom(s_conn, s_status_handle, om);
    }
}
