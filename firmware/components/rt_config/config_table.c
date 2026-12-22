#include "config.h"

#include <string.h>

#define OFF(f) offsetof(app_config_t, f)

/* Signal/sigma start values follow AN5870 table 5. macro_period 150 and k_sigma 2 were tuned on
 * the device: sigma ~2 mm instead of 3-5 mm at macro 30, so the threshold sits 7-9 mm below the ground. */
const cfg_desc_t g_cfg_desc[] = {
    {"mode", "mode", 0xBA, true, 0, 2, MODE_PHOTO, OFF(mode), "0=photo 1=count (no camera) 2=both"},
    {"count_gap_ms", "count_gap", 0xBB, false, 100, 60000, 1000, OFF(count_gap_ms), "sensor clear this long -> its event ends"},
    {"count_merge_ms", "count_merge", 0xBC, false, 0, 5000, 300, OFF(count_merge_ms), "neighbour sees it within this time -> same animal (0=off)"},
    {"profile", "profile", 0xAD, true, 0, 4, PROFILE_ECO, OFF(profile), "0=eco(100ms) 1=balanced(50ms) 2=fast(20ms) 3=custom 4=max(12ms, macro 50)"},
    {"inter_measurement_ms", "im_ms", 0xA3, true, 10, 60000, 100, OFF(inter_measurement_ms), "sensor measuring interval"},
    {"macro_period", "macro", 0xA2, true, 1, 200, 150, OFF(macro_period), "integration time: higher = less noise, more current (255 measured unusable)"},
    {"sigma_thresh_mm", "sigma", 0xA1, true, 1, 16383, 45, OFF(sigma_thresh_mm), "max sigma of a valid measurement"},
    {"signal_thresh_kcps", "signal", 0xA0, true, 1, 16383, 1600, OFF(signal_thresh_kcps), "min signal of a valid measurement"},
    {"roi", "roi", 0xB1, true, 4, 16, 16, OFF(roi), "SPAD array width 4..16"},
    {"min_margin_mm", "min_margin", 0xA4, true, 1, 500, 3, OFF(min_margin_mm), "minimum margin below background"},
    {"k_sigma_x10", "k_sigma", 0xA5, true, 0, 200, 20, OFF(k_sigma_x10), "margin = k * measured sigma (x10)"},
    {"margin_pct_x10", "margin_pct", 0xB2, true, 0, 500, 0, OFF(margin_pct_x10), "extra margin in % of distance (x10)"},
    {"max_range_mm", "max_range", 0xA6, true, 10, 4000, 1300, OFF(max_range_mm), "threshold if nothing is in range"},
    {"max_sd_x10", "max_sd", 0xB3, true, 1, 5000, 150, OFF(max_sd_x10), "max sigma (mm x10) of a stable background"},
    {"confirm_count", "confirm", 0xA7, false, 0, 5, 1, OFF(confirm_count), "extra confirmation measurements (single-sample outliers seen in ULP mode)"},
    {"series_interval_ms", "ser_int", 0xA8, false, 200, 60000, 3000, OFF(series_interval_ms), "photo interval while present"},
    {"series_max", "ser_max", 0xA9, false, 1, 1000, 20, OFF(series_max), "photos per series"},
    {"stale_after_min", "stale_min", 0xAA, false, 0, 1440, 10, OFF(stale_after_min), "unchanged object -> new background (0=off)"},
    {"stale_band_mm", "stale_band", 0xB4, false, 1, 200, 8, OFF(stale_band_mm), "'unchanged' distance band"},
    {"rebaseline_h", "rebase_h", 0xB5, false, 0, 168, 6, OFF(rebaseline_h), "periodic new baseline (0=off)"},
    {"setup_countdown_s", "countdown", 0xAF, false, 0, 120, 3, OFF(setup_countdown_s), "hands-off countdown before calibration"},
    {"walktest_s", "walktest_s", 0xAE, false, 0, 3600, 60, OFF(walktest_s), "walk test duration (started by console or BLE)"},
    {"walktest_cam", "walktest_cam", 0xB8, false, 0, 1, 0, OFF(walktest_cam), "trigger camera during walk test"},
    {"focus_lead_ms", "focus_lead", 0xAB, false, 0, 2000, 10, OFF(focus_lead_ms), "focus before shutter"},
    {"shutter_pulse_ms", "shutter_ms", 0xAC, false, 10, 5000, 500, OFF(shutter_pulse_ms), "shutter pulse length"},
    {"keepalive_s", "keepalive", 0xB9, false, 0, 3600, 0, OFF(keepalive_s), "periodic focus pulse to keep camera awake (0=off)"},
    {"temp_check_min", "temp_min", 0xB6, false, 1, 1440, 30, OFF(temp_check_min), "housekeeping interval"},
    {"temp_delta_c", "temp_delta", 0xB7, false, 1, 50, 8, OFF(temp_delta_c), "temperature change for re-init"},
    {"led_in_field", "led_field", 0xB0, false, 0, 1, 0, OFF(led_in_field), "flash LED on triggers in field mode"},
};
const size_t g_cfg_count = sizeof(g_cfg_desc) / sizeof(g_cfg_desc[0]);

static int32_t *field(app_config_t *c, const cfg_desc_t *d)
{
    return (int32_t *)((uint8_t *)c + d->offset);
}

void cfg_defaults(app_config_t *c)
{
    for (size_t i = 0; i < g_cfg_count; i++) {
        *field(c, &g_cfg_desc[i]) = g_cfg_desc[i].def;
    }
}

const cfg_desc_t *cfg_find(const char *name)
{
    for (size_t i = 0; i < g_cfg_count; i++) {
        if (strcmp(g_cfg_desc[i].name, name) == 0) {
            return &g_cfg_desc[i];
        }
    }
    return NULL;
}

const cfg_desc_t *cfg_find_ble(uint8_t id)
{
    for (size_t i = 0; i < g_cfg_count; i++) {
        if (g_cfg_desc[i].ble_id == id) {
            return &g_cfg_desc[i];
        }
    }
    return NULL;
}

int32_t cfg_get(const app_config_t *c, const cfg_desc_t *d)
{
    return *(const int32_t *)((const uint8_t *)c + d->offset);
}

bool cfg_set(app_config_t *c, const cfg_desc_t *d, int32_t value)
{
    if (!d || value < d->min || value > d->max) {
        return false;
    }
    if (d->offset == OFF(mode) && c->mode == MODE_PHOTO && value != MODE_PHOTO && c->profile == PROFILE_ECO) {
        c->mode = value;
        return cfg_set(c, cfg_find("profile"), PROFILE_BALANCED);
    }
    *field(c, d) = value;
    if (d->offset == OFF(profile)) {
        static const int32_t im[] = {100, 50, 20};
        if (value <= PROFILE_FAST) {
            c->inter_measurement_ms = im[value];
            c->macro_period = cfg_find("macro_period")->def;
        } else if (value == PROFILE_MAX) {
            c->inter_measurement_ms = 12;
            c->macro_period = 50;
        }
    } else if (d->offset == OFF(inter_measurement_ms) || d->offset == OFF(macro_period)) {
        c->profile = PROFILE_CUSTOM;
    }
    return true;
}
