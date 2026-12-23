#include "config.h"

#include "esp_log.h"
#include "nvs.h"

#define NS "cfg"

static const char *TAG = "config";

void cfg_load(app_config_t *c)
{
    cfg_defaults(c);
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    /* Only values that differ from the default are stored; they are loaded as-is (no profile
     * side effects). Everything else follows the defaults of the running firmware. */
    for (size_t i = 0; i < g_cfg_count; i++) {
        const cfg_desc_t *d = &g_cfg_desc[i];
        int32_t v;
        if (nvs_get_i32(h, d->key, &v) != ESP_OK) {
            continue;
        }
        if (v >= d->min && v <= d->max) {
            *(int32_t *)((uint8_t *)c + d->offset) = v;
        } else {
            ESP_LOGW(TAG, "stored %s out of range, using default", d->name);
        }
    }
    nvs_close(h);
}

void cfg_save(const app_config_t *c)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGE(TAG, "nvs_open failed");
        return;
    }
    /* Default values are not stored, so a new firmware with changed defaults reaches every
     * setting the user did not change. */
    for (size_t i = 0; i < g_cfg_count; i++) {
        const cfg_desc_t *d = &g_cfg_desc[i];
        int32_t v = cfg_get(c, d);
        if (v == d->def) {
            nvs_erase_key(h, d->key); /* ESP_ERR_NVS_NOT_FOUND if it was not stored: fine */
        } else {
            nvs_set_i32(h, d->key, v);
        }
    }
    nvs_commit(h);
    nvs_close(h);
}

void cfg_erase(void)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_all(h);
        nvs_commit(h);
        nvs_close(h);
    }
}
