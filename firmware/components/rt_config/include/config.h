/*
 * Runtime configuration. All parameters are int32 with a validated range,
 * persisted in NVS and settable via console (by name) and BLE (by id).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* max: the fastest the sensor can do with acceptable noise (measured: 12 ms needs macro period <= 50,
 * sd 2.9 mm instead of 2.0 mm at 150). custom stays 3 because the value is stored in NVS. */
typedef enum { PROFILE_ECO = 0, PROFILE_BALANCED = 1, PROFILE_FAST = 2, PROFILE_CUSTOM = 3, PROFILE_MAX = 4 } cfg_profile_t;

/* What a detection does: take photos, count events (no camera), or both. */
typedef enum { MODE_PHOTO = 0, MODE_COUNT = 1, MODE_BOTH = 2 } cfg_mode_t;

typedef struct {
    int32_t mode;
    int32_t count_gap_ms;
    int32_t count_merge_ms;
    /* sensor (ULP mode) */
    int32_t profile;
    int32_t inter_measurement_ms;
    int32_t macro_period;
    int32_t sigma_thresh_mm;
    int32_t signal_thresh_kcps;
    int32_t roi;
    /* detection */
    int32_t min_margin_mm;
    int32_t k_sigma_x10;
    int32_t margin_pct_x10;
    int32_t max_range_mm;
    int32_t max_sd_x10;
    int32_t confirm_count;
    /* series */
    int32_t series_interval_ms;
    int32_t series_max;
    int32_t stale_after_min;
    int32_t stale_band_mm;
    int32_t rebaseline_h;
    /* setup */
    int32_t setup_countdown_s;
    int32_t walktest_s;
    int32_t walktest_cam;
    /* camera */
    int32_t focus_lead_ms;
    int32_t shutter_pulse_ms;
    int32_t keepalive_s;
    /* misc */
    int32_t temp_check_min;
    int32_t temp_delta_c;
    int32_t led_in_field;
} app_config_t;

typedef struct {
    const char *name;    /* console name */
    const char *key;     /* NVS key (<= 15 chars) */
    uint8_t ble_id;      /* BLE config type id */
    bool sensor_param;   /* change requires sensor re-init + new baseline */
    int32_t min, max, def;
    size_t offset;
    const char *help;
} cfg_desc_t;

extern const cfg_desc_t g_cfg_desc[];
extern const size_t g_cfg_count;

void cfg_defaults(app_config_t *c);
const cfg_desc_t *cfg_find(const char *name);
const cfg_desc_t *cfg_find_ble(uint8_t id);
int32_t cfg_get(const app_config_t *c, const cfg_desc_t *d);
/* Validates and sets a value. Setting "profile" applies its preset, setting a
 * preset parameter switches the profile to custom. Switching from photo to a
 * counting mode while on "eco" selects "balanced" (counting needs more samples
 * of fast animals). Returns false if out of range. */
bool cfg_set(app_config_t *c, const cfg_desc_t *d, int32_t value);

/* NVS persistence (ESP-IDF only) */
void cfg_load(app_config_t *c);
void cfg_save(const app_config_t *c);
void cfg_erase(void);
