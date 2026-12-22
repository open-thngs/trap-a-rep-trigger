/*
 * RepTrap application: setup, detection fast path, photo series, housekeeping,
 * light sleep (field mode) and service mode (USB: console + BLE).
 *
 * Mode switches (USB plugged / unplugged, BLE off after the setup window) are
 * done with esp_restart(): the sensors keep running and keep their I2C
 * addresses, baselines are carried over in RTC memory.
 */
#include "app.h"

#include <inttypes.h>
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/time.h>

#include "ble.h"
#include "camera.h"
#include "cmds.h"
#include "driver/usb_serial_jtag.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_rom_crc.h"
#include "esp_rom_sys.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "events.h"
#include "led.h"
#include "nvs.h"
#include "power.h"
#include "tof_array.h"
#include "triglog.h"

static const char *TAG = "app";

#define RTC_MAGIC 0x52545031u /* "RTP1" */
#define BUTTON_LONG_MS 3000
#define BLE_WINDOW_MS (10 * 60 * 1000)
#define BASELINE_RETRIES 3
#define REJECT_LOG_GAP_MS 10000
#define FAST_CONFIRM_MS 20 /* sensor interval while confirming (a measurement at macro period 150 takes 17-20 ms) */

/* ---------------------------------------------------------------- state */

typedef struct {
    uint32_t magic;
    uint32_t crc;
    /* crc covers everything below */
    uint8_t present;
    uint8_t ble_off;      /* BLE window is over */
    uint8_t forced_field; /* "sleep" command: field mode although USB is connected */
    uint8_t need_setup;   /* run the setup (countdown + calibration) after restart */
    det_baseline_t base[BOARD_TOF_COUNT];
    float temp_base_c;
    int64_t calib_s;
} rtc_state_t;

static RTC_NOINIT_ATTR rtc_state_t s_rtc;

typedef enum { MSG_CMD = 1 } msg_type_t;

typedef struct {
    msg_type_t type;
    app_cmd_t cmd;
    SemaphoreHandle_t done;
    esp_err_t *result;
} app_msg_t;

static QueueHandle_t s_q;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

static app_config_t s_cfg;
static app_status_t s_st;      /* protected by s_mux for readers in other tasks */
static det_series_t s_series;
static bool s_vbus_boot;
static bool s_forced_field;
static bool s_ble_on;
static int64_t s_calib_s;
static int64_t s_walk_end_ms;
static int64_t s_next_house_ms;
static int64_t s_next_keepalive_ms;
static int64_t s_ble_window_end_ms;
static int64_t s_last_reject_log_ms[BOARD_TOF_COUNT];
static det_counter_t s_cnt; /* counting mode: one track per sensor */
static int64_t s_live_seen_ms[BOARD_TOF_COUNT]; /* walk test: last detection per sensor */
static led_color_t s_live_color = LED_OFF;

static void count_finish(int i);

/* console output only in service mode (no USB host in the field) */
#define SAY(...)                      \
    do {                              \
        if (s_st.service_mode) {      \
            printf(__VA_ARGS__);      \
        }                             \
    } while (0)

/* "watch" (console command): detection runs as usual and every decision is also reported as an
 * @ line for the page tools/live (view "Gerät"). Times are ms since boot. */
static volatile bool s_watch;
#define WATCH(...)                    \
    do {                              \
        if (s_watch) {                \
            printf(__VA_ARGS__);      \
        }                             \
    } while (0)

static inline int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static const char *const k_rej_name[] = {"none", "status", "distance", "i2c", "confirm"};

/* @I / @C / @B lines: timing and geometry, what detection does, baselines (live and watch) */
static void print_info(const app_config_t *c, uint8_t mask)
{
    printf("@I,%" PRId32 ",%" PRId32 ",%u,%u,%u\n", c->inter_measurement_ms, c->macro_period, mask, BOARD_TOF_PITCH_MM,
           BOARD_TOF_FOV_DEG_X10);
    printf("@C,%" PRId32 ",%" PRId32 ",%" PRId32 ",%" PRId32 ",%" PRId32 ",%" PRId32 "\n", c->mode, c->confirm_count,
           c->series_interval_ms, c->series_max, c->count_gap_ms, c->count_merge_ms);
}
static void print_base(int i, const det_baseline_t *b)
{
    printf("@B,%d,%s,%u,%u,%u,%u,%u,%u\n", i + 1, det_kind_name(b->kind), b->valid_pct, b->mean_mm, b->sd_x10,
           b->d_low_mm, b->margin_mm, b->threshold_mm);
}
static void watch_bases(void)
{
    if (s_watch) {
        for (int i = 0; i < BOARD_TOF_COUNT; i++) {
            print_base(i, &s_st.base[i]);
        }
    }
}
static void watch_sample(int i, int64_t t_ms, const vl53_meas_t *m)
{
    WATCH("@D,%" PRId64 ",%d,%u,%u\n", t_ms, i + 1, m->distance_mm, m->status);
}

static int64_t wall_s(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return tv.tv_sec;
}

static void set_state(app_state_t st)
{
    portENTER_CRITICAL(&s_mux);
    s_st.state = st;
    portEXIT_CRITICAL(&s_mux);
}

static void publish_status(void)
{
    portENTER_CRITICAL(&s_mux);
    s_st.accepted = triglog_total(LOG_ACCEPTED);
    s_st.rejected = triglog_total(LOG_REJECTED);
    s_st.series = triglog_total(LOG_SERIES);
    s_st.mode = (uint8_t)s_cfg.mode;
    s_st.active_mask = 0;
    for (int i = 0; i < BOARD_TOF_COUNT; i++) {
        s_st.active_mask |= s_cnt.t[i].active ? (uint8_t)(1u << i) : 0;
    }
    s_st.counted = events_counted();
    s_st.animals = events_animals();
    portEXIT_CRITICAL(&s_mux);
    if (s_ble_on) {
        ble_notify_status();
    }
}

static bool armed(int i)
{
    return (s_st.present_mask & (1u << i)) && s_st.base[i].threshold_mm > 0;
}

static tof_settings_t settings(void)
{
    tof_settings_t t = {
        .interval_ms = (uint16_t)s_cfg.inter_measurement_ms,
        .macro_period = (uint16_t)s_cfg.macro_period,
        .sigma_mm = (uint16_t)s_cfg.sigma_thresh_mm,
        .signal_kcps = (uint16_t)s_cfg.signal_thresh_kcps,
        .roi = (uint8_t)s_cfg.roi,
    };
    return t;
}

static det_params_t det_params(void)
{
    det_params_t p;
    det_params_default(&p);
    p.min_margin_mm = (uint16_t)s_cfg.min_margin_mm;
    p.k_sigma_x10 = (uint16_t)s_cfg.k_sigma_x10;
    p.margin_pct_x10 = (uint16_t)s_cfg.margin_pct_x10;
    p.max_range_mm = (uint16_t)s_cfg.max_range_mm;
    p.max_sd_x10 = (uint16_t)s_cfg.max_sd_x10;
    return p;
}

static bool counting(void)
{
    return s_cfg.mode != MODE_PHOTO;
}

static bool photos(void)
{
    return s_cfg.mode != MODE_COUNT;
}

static det_ev_params_t ev_params(void)
{
    det_ev_params_t p = {
        .gap_ms = (uint32_t)s_cfg.count_gap_ms,
        .merge_ms = (uint32_t)s_cfg.count_merge_ms,
        .stale_ms = (uint32_t)s_cfg.stale_after_min * 60u * 1000u,
        .stale_band_mm = (uint16_t)s_cfg.stale_band_mm,
    };
    return p;
}

static det_ser_params_t ser_params(void)
{
    det_ser_params_t p = {
        .interval_ms = (uint32_t)s_cfg.series_interval_ms,
        .max_count = (uint16_t)s_cfg.series_max,
        .stale_ms = (uint32_t)s_cfg.stale_after_min * 60u * 1000u,
        .stale_band_mm = (uint16_t)s_cfg.stale_band_mm,
    };
    return p;
}

/* ---------------------------------------------------------------- RTC state */

static uint32_t rtc_crc(void)
{
    const uint8_t *p = (const uint8_t *)&s_rtc.present;
    size_t len = sizeof(s_rtc) - offsetof(rtc_state_t, present);
    return esp_rom_crc32_le(0, p, len);
}

static bool rtc_valid(void)
{
    return s_rtc.magic == RTC_MAGIC && s_rtc.crc == rtc_crc();
}

static void rtc_invalidate(void)
{
    s_rtc.magic = 0;
}

static void restart_with(bool ble_off, bool forced_field, bool need_setup)
{
    for (int i = 0; i < BOARD_TOF_COUNT; i++) {
        if (s_cnt.t[i].active) {
            count_finish(i);
        }
    }
    s_rtc.present = s_st.present_mask;
    s_rtc.ble_off = ble_off;
    s_rtc.forced_field = forced_field;
    s_rtc.need_setup = need_setup;
    memcpy(s_rtc.base, s_st.base, sizeof(s_rtc.base));
    s_rtc.temp_base_c = s_st.temp_base_c;
    s_rtc.calib_s = s_calib_s;
    s_rtc.crc = rtc_crc();
    s_rtc.magic = RTC_MAGIC;
    camera_release();
    led_set(LED_OFF);
    triglog_flush();
    esp_restart();
}

/* ---------------------------------------------------------------- factory calibration */

typedef struct {
    int16_t offset_mm;
    uint16_t xtalk_kcps;
} factory_t;

static void factory_load(void)
{
    nvs_handle_t h;
    if (nvs_open("factory", NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    for (int i = 0; i < BOARD_TOF_COUNT; i++) {
        char key[4] = {'s', (char)('1' + i), 0};
        factory_t f;
        size_t len = sizeof(f);
        if (nvs_get_blob(h, key, &f, &len) == ESP_OK && len == sizeof(f)) {
            tof_set_factory(i, true, f.offset_mm, f.xtalk_kcps);
        }
    }
    nvs_close(h);
}

static void factory_save(int i, const factory_t *f)
{
    nvs_handle_t h;
    if (nvs_open("factory", NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    char key[4] = {'s', (char)('1' + i), 0};
    nvs_set_blob(h, key, f, sizeof(*f));
    nvs_commit(h);
    nvs_close(h);
}

/* ---------------------------------------------------------------- sensors */

static void stop_all(void)
{
    for (int i = 0; i < BOARD_TOF_COUNT; i++) {
        if (s_st.present_mask & (1u << i)) {
            tof_stop(i);
        }
    }
}

static void arm_all(void)
{
    tof_settings_t t = settings();
    for (int i = 0; i < BOARD_TOF_COUNT; i++) {
        if (!(s_st.present_mask & (1u << i))) {
            continue;
        }
        if (s_st.base[i].threshold_mm > 0) {
            if (tof_arm(i, &t, s_st.base[i].threshold_mm) != ESP_OK) {
                ESP_LOGE(TAG, "sensor %d: arm failed", i + 1);
            }
        } else {
            tof_stop(i);
        }
    }
}

static void clear_all(void)
{
    for (int i = 0; i < BOARD_TOF_COUNT; i++) {
        if (armed(i)) {
            tof_clear(i);
        }
    }
}

/* Baseline of one sensor; all other sensors must be stopped (mutual interference). */
static void baseline_one(int i, const det_params_t *p, det_baseline_t *b)
{
    memset(b, 0, sizeof(*b));
    for (int attempt = 0; attempt < BASELINE_RETRIES; attempt++) {
        if (tof_baseline(i, p, b) != ESP_OK) {
            memset(b, 0, sizeof(*b)); /* kind NONE, threshold 0 -> disabled */
            continue;
        }
        if (b->kind != DET_KIND_UNSTABLE) {
            return;
        }
        ESP_LOGW(TAG, "sensor %d unstable, retry", i + 1);
        vTaskDelay(pdMS_TO_TICKS(500));
    }
}

/*
 * (Re-)initialise and calibrate the sensors. keep_mask: sensors that keep their
 * current baseline (object in front of them during a drift re-calibration).
 */
static void calibrate(uint8_t keep_mask)
{
    app_state_t prev = s_st.state;
    set_state(APP_STATE_CALIBRATING);
    stop_all();
    tof_settings_t t = settings();
    det_params_t p = det_params();
    for (int i = 0; i < BOARD_TOF_COUNT; i++) {
        if (!(s_st.present_mask & (1u << i)) || (keep_mask & (1u << i))) {
            continue;
        }
        det_baseline_t b = {0};
        if (tof_configure(i, &t) == ESP_OK) {
            tof_stop(i);
            baseline_one(i, &p, &b);
        }
        portENTER_CRITICAL(&s_mux);
        s_st.base[i] = b;
        portEXIT_CRITICAL(&s_mux);
        triglog_add(LOG_CALIBRATED, (uint8_t)i, b.kind, 0, b.d_low_mm, b.threshold_mm);
    }
    float tc = power_chip_temp();
    portENTER_CRITICAL(&s_mux);
    s_st.temp_c = tc;
    s_st.temp_base_c = tc;
    portEXIT_CRITICAL(&s_mux);
    s_calib_s = wall_s();
    arm_all();
    set_state(prev == APP_STATE_CALIBRATING ? APP_STATE_READY : prev);
    publish_status();
    watch_bases();
}

static led_color_t kind_color(uint8_t kind)
{
    switch (kind) {
    case DET_KIND_GROUND: return LED_GREEN;
    case DET_KIND_OPEN: return LED_CYAN;
    case DET_KIND_EDGE: return LED_YELLOW;
    case DET_KIND_BLOCKED: return LED_MAGENTA;
    default: return LED_RED; /* missing, failed, unstable */
    }
}

/* One blink per sensor in its classification color, then blue blinks = photos (max 10). */
static void show_status(void)
{
    for (int i = 0; i < BOARD_TOF_COUNT; i++) {
        led_color_t c = (s_st.present_mask & (1u << i)) ? kind_color(s_st.base[i].kind) : LED_RED;
        led_blink(c, 1, 400, 250);
    }
}

static void print_baselines(void)
{
    for (int i = 0; i < BOARD_TOF_COUNT; i++) {
        const det_baseline_t *b = &s_st.base[i];
        if (!(s_st.present_mask & (1u << i))) {
            SAY("  sensor %d: missing\n", i + 1);
            continue;
        }
        SAY("  sensor %d: %-8s valid %3u%%  mean %4u  sd %u.%u  low %4u  margin %3u  -> threshold %4u mm\n", i + 1,
               det_kind_name(b->kind), b->valid_pct, b->mean_mm, b->sd_x10 / 10, b->sd_x10 % 10, b->d_low_mm,
               b->margin_mm, b->threshold_mm);
    }
}

/* ---------------------------------------------------------------- camera */

/* Focus is already on since t0_us; shutter after the focus lead time. Returns the time of the
 * shutter signal. */
static int64_t take_photo(int64_t t0_us)
{
    camera_focus(true);
    int64_t wait_us = t0_us + (int64_t)s_cfg.focus_lead_ms * 1000 - esp_timer_get_time();
    if (wait_us > 1000) {
        vTaskDelay(pdMS_TO_TICKS((wait_us + 999) / 1000));
    } else if (wait_us > 0) {
        esp_rom_delay_us((uint32_t)wait_us);
    }
    camera_shutter(true);
    int64_t shutter_us = esp_timer_get_time();
    vTaskDelay(pdMS_TO_TICKS(s_cfg.shutter_pulse_ms));
    camera_release();
    return shutter_us;
}

static void trigger_led(void)
{
    if (s_st.service_mode) {
        led_blink(LED_GREEN, 1, 60, 0);
    } else if (s_cfg.led_in_field) {
        led_blink(LED_GREEN, 1, 30, 0);
    }
}

/* Unchanged object for stale_after_min -> it is the new background of that sensor. */
static void rebaseline(uint8_t sensor)
{
    stop_all();
    det_params_t p = det_params();
    det_baseline_t b;
    baseline_one(sensor, &p, &b);
    portENTER_CRITICAL(&s_mux);
    s_st.base[sensor] = b;
    portEXIT_CRITICAL(&s_mux);
    triglog_add(LOG_REBASELINE, sensor, b.kind, 0, b.d_low_mm, b.threshold_mm);
    if (s_watch) {
        printf("@Z,%" PRId64 ",%d\n", now_ms(), sensor + 1);
        print_base(sensor, &b);
    }
    arm_all();
}

/* ---------------------------------------------------------------- counting */

/* background distance for the "height" of an event, 0 if there is no ground */
static uint16_t ground_of(int i)
{
    const det_baseline_t *b = &s_st.base[i];
    bool ground = b->kind == DET_KIND_GROUND || b->kind == DET_KIND_EDGE || b->kind == DET_KIND_UNSTABLE;
    return ground ? b->mean_mm : 0;
}

static void count_hit(int i, uint16_t dist)
{
    if (s_st.state == APP_STATE_WALKTEST || s_st.state == APP_STATE_CALIBRATING) {
        return; /* walk test only blinks, nothing is stored */
    }
    det_ev_params_t p = ev_params();
    if (det_count_hit(&s_cnt, &p, now_ms(), (uint8_t)i, dist, ground_of(i))) {
        rebaseline((uint8_t)i);
    }
}

/* Event of sensor i is over: store it. */
static void count_finish(int i)
{
    const det_track_t *t = &s_cnt.t[i];
    int64_t now_us = esp_timer_get_time();
    struct timeval tv;
    gettimeofday(&tv, NULL);
    /* device time of the start = now - (now - start) */
    int64_t start_us = (int64_t)tv.tv_sec * 1000000 + tv.tv_usec - (now_us - t->start_ms * 1000);
    int64_t dur = t->last_ms - t->start_ms;
    ev_rec_t r = {
        .t_s = (uint32_t)(start_us / 1000000),
        .type = EV_REC_EVENT,
        .sensor = (uint8_t)i,
        .flags = t->flags,
        .start_cs = (uint8_t)((start_us % 1000000) / 10000),
        .v = (uint32_t)(dur > 0 ? dur : 0),
        .group = (uint8_t)t->group,
        .height_mm = (uint8_t)(t->max_height_mm > 255 ? 255 : t->max_height_mm),
        .min_dist_mm = t->min_dist_mm,
    };
    if (events_append(&r) != 0) {
        ESP_LOGE(TAG, "event store write failed");
    }
    const int64_t start_ms = t->start_ms;
    const unsigned max_h = t->max_height_mm, group = t->group;
    det_count_done(&s_cnt, (uint8_t)i);
    publish_status();
    WATCH("@N,%" PRId64 ",%d,%" PRId64 ",%" PRIu32 ",%u,%u,%u,%u,%u,%" PRIu32 ",%" PRIu32 "\n", now_ms(), i + 1, start_ms, r.v,
          r.min_dist_mm, max_h, (r.flags & DET_EV_FLAG_FIRST) ? 1 : 0, (r.flags & DET_EV_FLAG_STALE) ? 1 : 0, group,
          events_counted(), events_animals());
    SAY("COUNT sensor %d: %" PRIu32 " ms, min %u mm, height %u mm, animal %s%s -> %" PRIu32 " events, %" PRIu32
        " animals\n",
        i + 1, r.v, r.min_dist_mm, r.height_mm, (r.flags & DET_EV_FLAG_FIRST) ? "new" : "same as neighbour",
        (r.flags & DET_EV_FLAG_STALE) ? " (stale)" : "", events_counted(), events_animals());
    if (s_st.service_mode) {
        led_blink(LED_CYAN, 1, 60, 0);
    } else if (s_cfg.led_in_field) {
        led_blink(LED_CYAN, 1, 30, 0);
    }
}

/* ---------------------------------------------------------------- detection fast path */

static void on_detection(int i)
{
    const bool walk = s_st.state == APP_STATE_WALKTEST;
    if (walk) {
        /* live view: every single measurement below the threshold, no confirmation */
        vl53_meas_t m;
        const det_baseline_t *b = &s_st.base[i];
        if (tof_read(i, &m) == ESP_OK && det_is_detection(b, m.status, m.distance_mm)) {
            int64_t now = now_ms();
            watch_sample(i, now, &m);
            bool fresh = now - s_live_seen_ms[i] > 2 * s_cfg.inter_measurement_ms + 50;
            s_live_seen_ms[i] = now;
            SAY("walktest sensor %d: %u mm (background %u, threshold %u)\n", i + 1, m.distance_mm, b->mean_mm,
                b->threshold_mm);
            if (fresh) {
                triglog_add(LOG_WALKTEST, (uint8_t)i, m.status, 0, m.distance_mm, b->threshold_mm);
                if (s_cfg.walktest_cam) {
                    take_photo(esp_timer_get_time());
                }
            }
        }
        tof_clear(i);
        return;
    }
    if (counting() && s_cnt.t[i].active) {
        /* event already confirmed: every valid sample keeps it alive */
        vl53_meas_t m;
        if (tof_read(i, &m) == ESP_OK) {
            watch_sample(i, now_ms(), &m);
            if (det_is_detection(&s_st.base[i], m.status, m.distance_mm)) {
                count_hit(i, m.distance_mm);
            }
        }
        tof_clear(i);
        return;
    }
    const bool cam = photos() && s_st.state != APP_STATE_SERIES;
    const int64_t t0 = esp_timer_get_time();
    if (cam) {
        camera_focus(true); /* focus immediately, validation runs during the focus lead time */
    }

    const det_baseline_t *b = &s_st.base[i];
    vl53_meas_t m = {0};
    uint8_t reason = REJ_NONE;
    if (tof_read(i, &m) != ESP_OK) {
        reason = REJ_I2C;
    } else if (m.status != 0) {
        reason = REJ_STATUS;
    } else if (!det_is_detection(b, m.status, m.distance_mm)) {
        reason = REJ_DISTANCE;
    }
    /* Confirmation without waiting a whole measuring interval: restart this sensor right away
     * with a short interval, so the next sample follows within about FAST_CONFIRM_MS. */
    bool fast = false;
    if (reason == REJ_NONE && s_cfg.confirm_count > 0 && s_cfg.inter_measurement_ms > FAST_CONFIRM_MS) {
        fast = tof_sample_mode(i, FAST_CONFIRM_MS) == ESP_OK;
    }
    uint16_t d2 = 0; /* the confirmation sample (watch) */
    for (int c = 0; c < s_cfg.confirm_count && reason == REJ_NONE; c++) {
        if (!fast) {
            tof_clear(i);
        }
        vl53_meas_t m2;
        /* only the next sample counts: the sensor's period is the interval + up to 9 % offset
         * (sample mode: every sample interrupts; threshold mode: no interrupt = not below) */
        uint32_t period = (uint32_t)s_cfg.inter_measurement_ms;
        uint32_t to = fast ? 2 * FAST_CONFIRM_MS + 10 /* first sample after a restart: up to 2 periods */
                           : period + period / 4 + 4;
        esp_err_t w = tof_wait_sample(i, to, &m2);
        d2 = w == ESP_OK ? m2.distance_mm : 0;
        if (w != ESP_OK || !det_is_detection(b, m2.status, m2.distance_mm)) {
            reason = REJ_CONFIRM;
        }
        if (fast) {
            tof_clear(i);
        }
    }
    const int64_t t_conf = esp_timer_get_time();
    if (fast) { /* back to the normal interval and the threshold interrupt */
        tof_settings_t st = settings();
        if (tof_arm(i, &st, b->threshold_mm) != ESP_OK) {
            ESP_LOGE(TAG, "sensor %d: arm failed", i + 1);
        }
    }

    if (reason != REJ_NONE) {
        camera_release();
        tof_clear(i);
        int64_t now = now_ms();
        if (now - s_last_reject_log_ms[i] >= REJECT_LOG_GAP_MS) { /* rate limit (log in flash) */
            s_last_reject_log_ms[i] = now;
            triglog_add(LOG_REJECTED, (uint8_t)i, m.status, reason, m.distance_mm, b->threshold_mm);
            publish_status();
        }
        watch_sample(i, t0 / 1000, &m);
        WATCH("@X,%" PRId64 ",%d,%u,%u,%s,%u\n", now, i + 1, m.distance_mm, b->threshold_mm, k_rej_name[reason], d2);
        return;
    }

    int64_t t_shut = 0;
    if (cam) {
        t_shut = take_photo(t0);
    }

    watch_sample(i, t0 / 1000, &m); /* after the photo: printing must not delay it */
    if (counting()) {
        count_hit(i, m.distance_mm);
    }
    if (!photos() || s_st.state == APP_STATE_SERIES) {
        tof_clear(i);
        publish_status();
        return;
    }

    int64_t lat_ms = t_shut > 0 ? (t_shut - t0 + 999) / 1000 : 0; /* first sample -> shutter, for comparisons */
    if (lat_ms > 255) {
        lat_ms = 255;
    }
    triglog_add(LOG_ACCEPTED, (uint8_t)i, m.status, (uint8_t)(t_shut > 0 && lat_ms < 1 ? 1 : lat_ms), m.distance_mm,
                b->threshold_mm);
    det_ser_params_t sp = ser_params();
    det_series_start(&s_series, &sp, now_ms(), (uint8_t)i, m.distance_mm);
    set_state(APP_STATE_SERIES);
    clear_all();
    trigger_led();
    publish_status();
    WATCH("@P,%" PRId64 ",%d,%u,%u,%lld,%lld\n", t0 / 1000, i + 1, m.distance_mm, b->threshold_mm,
          (long long)((t_shut - t0) / 1000), (long long)((t_conf - t0) / 1000));
    if (s_st.service_mode) {
        printf("TRIGGER sensor %d: %u mm (threshold %u), shutter %lld ms after the first sample (confirmation %lld ms)\n",
               i + 1, m.distance_mm, b->threshold_mm, (long long)((t_shut - t0) / 1000), (long long)((t_conf - t0) / 1000));
    }
}

/* ---------------------------------------------------------------- series */

/* Fresh presence check: clear all interrupts, wait one measuring period. */
static bool presence(uint8_t *sensor, uint16_t *dist)
{
    clear_all();
    int64_t window = (int64_t)s_cfg.inter_measurement_ms + 9 + 60;
    if (window > 1500) {
        window = 1500;
    }
    int64_t end = now_ms() + window;
    uint8_t seen = 0;
    uint16_t d[BOARD_TOF_COUNT] = {0};
    uint8_t want = 0;
    for (int i = 0; i < BOARD_TOF_COUNT; i++) {
        if (armed(i)) {
            want |= 1u << i;
        }
    }
    while (now_ms() < end && seen != want) {
        for (int i = 0; i < BOARD_TOF_COUNT; i++) {
            if (!(want & (1u << i)) || (seen & (1u << i)) || !tof_int_low(i)) {
                continue;
            }
            vl53_meas_t m;
            const bool ok = tof_read(i, &m) == ESP_OK;
            if (ok) {
                watch_sample(i, now_ms(), &m);
            }
            if (ok && det_is_detection(&s_st.base[i], m.status, m.distance_mm)) {
                seen |= 1u << i;
                d[i] = m.distance_mm;
                if (counting()) {
                    count_hit(i, m.distance_mm);
                }
            }
            tof_clear(i);
        }
        if (seen & (1u << s_series.sensor)) {
            break; /* the sensor we are tracking is enough */
        }
        vTaskDelay(1);
    }
    if (!seen) {
        return false;
    }
    int pick = (seen & (1u << s_series.sensor)) ? s_series.sensor : __builtin_ctz(seen);
    *sensor = (uint8_t)pick;
    *dist = d[pick];
    return true;
}

static void series_step(void)
{
    uint8_t sensor = 0;
    uint16_t dist = 0;
    bool present = presence(&sensor, &dist);
    det_ser_params_t sp = ser_params();
    const det_ser_state_t before = s_series.state;
    const uint32_t n_before = s_series.count;
    det_ser_action_t act = det_series_check(&s_series, &sp, now_ms(), present, sensor, dist);
    switch (act) {
    case SER_ACT_TRIGGER:
        take_photo(esp_timer_get_time());
        WATCH("@S,%" PRId64 ",%d,%u,%u\n", now_ms(), sensor + 1, dist, (unsigned)s_series.count);
        triglog_add(LOG_SERIES, sensor, 0, 0, dist, s_st.base[sensor].threshold_mm);
        trigger_led();
        publish_status();
        break;
    case SER_ACT_REARM:
        WATCH("@R,%" PRId64 ",%u\n", now_ms(), (unsigned)n_before);
        clear_all();
        set_state(APP_STATE_READY);
        publish_status();
        break;
    case SER_ACT_REBASELINE:
        rebaseline(sensor);
        set_state(APP_STATE_READY);
        publish_status();
        break;
    case SER_ACT_NONE:
    default:
        if (before == SER_ACTIVE && s_series.state == SER_PAUSED) {
            WATCH("@F,%" PRId64 ",%u\n", now_ms(), (unsigned)s_series.count); /* full: pause until clear */
        }
        break;
    }
}

/* ---------------------------------------------------------------- setup / walk test */

static void start_walktest(int seconds)
{
    if (seconds <= 0) {
        set_state(APP_STATE_READY);
        s_ble_window_end_ms = now_ms() + BLE_WINDOW_MS;
        return;
    }
    s_walk_end_ms = now_ms() + (int64_t)seconds * 1000;
    clear_all();
    set_state(APP_STATE_WALKTEST);
    publish_status();
}

/* Countdown, background, result per sensor, armed. The walk test is not part of it (it is
 * started on its own: console or BLE), so the device is ready within seconds. */
static void setup(bool countdown)
{
    set_state(APP_STATE_CALIBRATING);
    publish_status();
    if (countdown && s_cfg.setup_countdown_s > 0) {
        SAY("Setup: hands off for %" PRId32 " s ...\n", s_cfg.setup_countdown_s);
        led_blink(LED_WHITE, (int)s_cfg.setup_countdown_s, 150, 850);
    }
    led_set(LED_YELLOW);
    calibrate(0);
    led_set(LED_OFF);
    SAY("Calibration:\n");
    print_baselines();
    show_status();
    led_blink(LED_GREEN, 2, 150, 150); /* armed */
    clear_all();
    set_state(APP_STATE_READY);
    s_ble_window_end_ms = now_ms() + BLE_WINDOW_MS;
    publish_status();
    s_next_house_ms = now_ms() + (int64_t)s_cfg.temp_check_min * 60000;
}

/* ---------------------------------------------------------------- housekeeping */

static void housekeeping(void)
{
    int64_t now = now_ms();
    if (s_st.state != APP_STATE_READY) {
        s_next_house_ms = now + 60000; /* postpone */
        return;
    }
    s_next_house_ms = now + (int64_t)s_cfg.temp_check_min * 60000;
    float tc = power_chip_temp();
    portENTER_CRITICAL(&s_mux);
    s_st.temp_c = tc;
    portEXIT_CRITICAL(&s_mux);
    bool drift = fabsf(tc - s_st.temp_base_c) >= (float)s_cfg.temp_delta_c;
    bool aged = s_cfg.rebaseline_h > 0 && wall_s() - s_calib_s >= (int64_t)s_cfg.rebaseline_h * 3600;
    if (drift || aged) {
        /* sensors that currently see something keep their baseline */
        uint8_t keep = 0;
        for (int i = 0; i < BOARD_TOF_COUNT; i++) {
            if (armed(i) && tof_int_low(i)) {
                keep |= 1u << i;
            }
        }
        triglog_add(LOG_DRIFT, 0xFF, drift ? 1 : 0, 0, (uint16_t)(int16_t)(tc * 10.0f),
                    (uint16_t)(int16_t)(s_st.temp_base_c * 10.0f));
        calibrate(keep);
    }
    triglog_flush();
}

/* ---------------------------------------------------------------- button */

static void on_button(void)
{
    int64_t t0 = now_ms();
    bool long_press = false;
    while (power_button()) {
        if (!long_press && now_ms() - t0 >= BUTTON_LONG_MS) {
            long_press = true;
            led_set(LED_MAGENTA);
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    led_set(LED_OFF);
    if (now_ms() - t0 < 30) {
        return; /* glitch */
    }
    if (long_press) {
        /* full setup again: also opens the BLE window in field mode */
        if (s_ble_on || (s_vbus_boot && !s_forced_field)) {
            setup(true);
        } else {
            restart_with(false, false, true);
        }
        return;
    }
    show_status();
}

/* ---------------------------------------------------------------- commands */

static void tof_stream(int n, int only, bool quiet)
{
    stop_all();
    uint8_t mask = 0;
    int64_t t_start[BOARD_TOF_COUNT] = {0}, t_first[BOARD_TOF_COUNT] = {0}, t_last[BOARD_TOF_COUNT] = {0};
    int valid[BOARD_TOF_COUNT] = {0};
    double sum[BOARD_TOF_COUNT] = {0}, sq[BOARD_TOF_COUNT] = {0};
    for (int i = 0; i < BOARD_TOF_COUNT; i++) {
        if ((s_st.present_mask & (1u << i)) && (only == 0 || only == i + 1)) {
            mask |= 1u << i;
            tof_sample_mode(i, (uint16_t)(s_cfg.inter_measurement_ms + (only ? 0 : i * 3)));
            t_start[i] = esp_timer_get_time();
        }
    }
    printf("sensor  dist  status  sigma  signal  ambient  spads  (threshold)\n");
    int64_t end = now_ms() + (int64_t)n * (s_cfg.inter_measurement_ms + 20) + 500;
    int got[BOARD_TOF_COUNT] = {0};
    bool done = mask == 0;
    while (!done && now_ms() < end) {
        done = true;
        for (int i = 0; i < BOARD_TOF_COUNT; i++) {
            if (!(mask & (1u << i)) || got[i] >= n) {
                continue;
            }
            done = false;
            if (!tof_int_low(i)) {
                continue;
            }
            t_last[i] = esp_timer_get_time();
            if (got[i] == 0) {
                t_first[i] = t_last[i];
            }
            vl53_meas_t m;
            if (tof_read(i, &m) == ESP_OK) {
                if (!quiet) {
                    printf("  %d    %4u   %3u    %4u   %5u   %5u   %4u   (%u)\n", i + 1, m.distance_mm, m.status,
                           m.sigma_mm, m.signal_kcps, m.ambient_kcps, m.spad_nb, s_st.base[i].threshold_mm);
                }
                if (m.status == 0) {
                    valid[i]++;
                    sum[i] += m.distance_mm;
                    sq[i] += (double)m.distance_mm * m.distance_mm;
                }
            }
            tof_clear(i);
            got[i]++;
        }
        vTaskDelay(1);
    }
    for (int i = 0; i < BOARD_TOF_COUNT; i++) { /* timing: first sample after start, then the period */
        if ((mask & (1u << i)) && got[i] >= 2) {
            double mean = valid[i] ? sum[i] / valid[i] : 0, var = valid[i] ? sq[i] / valid[i] - mean * mean : 0;
            printf("timing sensor %d: first sample %.1f ms after start, then every %.1f ms (%d samples); valid %d, "
                   "mean %.1f mm, sd %.2f mm\n",
                   i + 1, (t_first[i] - t_start[i]) / 1000.0, (t_last[i] - t_first[i]) / 1000.0 / (got[i] - 1), got[i],
                   valid[i], mean, var > 0 ? sqrt(var) : 0.0);
        }
    }
    stop_all();
    arm_all();
}

/* Stream for the live page (tools/live): every sample of every sensor as one machine-readable
 * line, until a key arrives, max_s passes, or the keepalive stops. Detection is off meanwhile.
 *   @I,<interval_ms>,<macro_period>,<present_mask>,<pitch_mm>,<fov_deg_x10>
 *   @C,<mode>,<confirm_count>,<series_interval_ms>,<series_max>,<count_gap_ms>,<count_merge_ms>
 *   @B,<sensor>,<kind>,<valid_pct>,<mean_mm>,<sd_x10>,<low_mm>,<margin_mm>,<threshold_mm>
 *   @L,<sensor>,<t_ms>,<dist_mm>,<status>,<sigma_mm>,<signal_kcps>,<ambient_kcps>
 *   @E,<reason>
 * '.' is the keepalive: once one arrived, 3 s without one ends the stream (page closed).
 * Any other byte ends it at once. */
#define LIVE_KEEPALIVE_MS 3000

static void live_stream(int max_s)
{
    stop_all();
    static const uint8_t pct[BOARD_TOF_COUNT] = BOARD_TOF_IM_OFFSET_PCT;
    uint8_t mask = 0;
    for (int i = 0; i < BOARD_TOF_COUNT; i++) {
        if (s_st.present_mask & (1u << i)) {
            /* the same small per-sensor offsets as in detection, so the pulses don't stay in step */
            uint32_t ms = (s_cfg.inter_measurement_ms * (100u + pct[i]) + 50u) / 100u;
            if (tof_sample_mode(i, (uint16_t)ms) == ESP_OK) {
                mask |= 1u << i;
            }
        }
    }
    /* @C: what detection would do with these samples: the page simulates photos and counting */
    print_info(&s_cfg, mask);
    for (int i = 0; i < BOARD_TOF_COUNT; i++) {
        print_base(i, &s_st.base[i]);
    }
    const char *why = "timeout";
    int64_t t0 = now_ms(), end = t0 + (int64_t)max_s * 1000, last_keep = 0;
    while (mask) {
        for (int i = 0; i < BOARD_TOF_COUNT; i++) {
            if (!(mask & (1u << i)) || !tof_int_low(i)) {
                continue;
            }
            vl53_meas_t m;
            if (tof_read(i, &m) == ESP_OK) {
                printf("@L,%d,%" PRId64 ",%u,%u,%u,%u,%u\n", i + 1, now_ms() - t0, m.distance_mm, m.status,
                       m.sigma_mm, m.signal_kcps, m.ambient_kcps);
            }
            tof_clear(i);
        }
        uint8_t ch;
        int64_t now = now_ms();
        if (usb_serial_jtag_read_bytes(&ch, 1, 0) > 0) {
            if (ch != '.') {
                why = "stopped";
                break;
            }
            last_keep = now;
        }
        if (last_keep && now - last_keep > LIVE_KEEPALIVE_MS) {
            why = "no keepalive";
            break;
        }
        if (now >= end) {
            break;
        }
        vTaskDelay(1);
    }
    if (!mask) {
        why = "no sensor";
    }
    stop_all();
    while (usb_serial_jtag_read_bytes(&(uint8_t){0}, 1, pdMS_TO_TICKS(30)) > 0) {
        /* drop keepalives still on the way, they would end up on the command line */
    }
    printf("@E,%s\n", why);
    arm_all();
}

static void factory_show(void)
{
    for (int i = 0; i < BOARD_TOF_COUNT; i++) {
        factory_t f;
        if (tof_get_factory(i, &f.offset_mm, &f.xtalk_kcps)) {
            printf("sensor %d: offset %d mm, xtalk %u kcps\n", i + 1, f.offset_mm, f.xtalk_kcps);
        } else {
            printf("sensor %d: not calibrated\n", i + 1);
        }
    }
}

static void factory_cal(int target_mm, app_factory_op_t op)
{
    if (op == APP_FACTORY_SHOW) {
        factory_show();
        return;
    }
    stop_all();
    if (op == APP_FACTORY_CLEAR) {
        nvs_handle_t h;
        if (nvs_open("factory", NVS_READWRITE, &h) == ESP_OK) {
            nvs_erase_all(h);
            nvs_commit(h);
            nvs_close(h);
        }
        for (int i = 0; i < BOARD_TOF_COUNT; i++) {
            tof_set_factory(i, false, 0, 0);
        }
        printf("factory calibration cleared\n");
        calibrate(0);
        return;
    }
    tof_settings_t t = settings();
    for (int i = 0; i < BOARD_TOF_COUNT; i++) {
        if (!(s_st.present_mask & (1u << i))) {
            continue;
        }
        factory_t f = {0};
        bool had = tof_get_factory(i, &f.offset_mm, &f.xtalk_kcps);
        if (op == APP_FACTORY_XTALK && !had) {
            printf("sensor %d: run the offset step first ('factory_cal 100')\n", i + 1);
            continue;
        }
        if (op == APP_FACTORY_OFFSET) {
            tof_set_factory(i, false, 0, 0);
        }
        if (tof_configure(i, &t) != ESP_OK) {
            printf("sensor %d: init failed\n", i + 1);
            continue;
        }
        tof_stop(i);
        uint16_t meas = 0;
        esp_err_t err = op == APP_FACTORY_XTALK
                            ? tof_cal_xtalk(i, (uint16_t)target_mm, &f.xtalk_kcps, &meas)
                            : tof_cal_offset(i, (uint16_t)target_mm, &f.offset_mm, &meas);
        tof_stop(i);
        if (err != ESP_OK) {
            printf("sensor %d: calibration failed (%s)\n", i + 1, esp_err_to_name(err));
            continue;
        }
        tof_get_factory(i, &f.offset_mm, &f.xtalk_kcps);
        factory_save(i, &f);
        printf("sensor %d: measured %u mm -> offset %d mm, xtalk %u kcps\n", i + 1, meas, f.offset_mm,
               f.xtalk_kcps);
    }
    calibrate(0);
}

static esp_err_t handle_cmd(const app_cmd_t *c)
{
    switch (c->id) {
    case APP_CMD_TRIGGER:
        take_photo(esp_timer_get_time());
        triglog_add(LOG_MANUAL, 0xFF, 0, 0, 0, 0);
        publish_status();
        return ESP_OK;
    case APP_CMD_CALIBRATE:
        setup(c->arg0 != 0);
        return ESP_OK;
    case APP_CMD_WALKTEST:
        if (c->arg0 < 0) { /* stop */
            if (s_st.state == APP_STATE_WALKTEST) {
                s_walk_end_ms = now_ms();
            }
            return ESP_OK;
        }
        start_walktest(c->arg0 > 0 ? (int)c->arg0 : (int)s_cfg.walktest_s);
        return ESP_OK;
    case APP_CMD_FACTORY_CAL:
        factory_cal(c->arg0 > 0 ? (int)c->arg0 : 100, (app_factory_op_t)c->arg1);
        return ESP_OK;
    case APP_CMD_TOF_STREAM:
        tof_stream(c->arg0 > 0 ? (int)c->arg0 : 20, (int)(c->arg1 & 0xFF), (c->arg1 & 0x100) != 0);
        return ESP_OK;
    case APP_CMD_LIVE:
        live_stream(c->arg0 > 0 ? (int)c->arg0 : 600);
        return ESP_OK;
    case APP_CMD_CONFIG_SET: {
        const cfg_desc_t *d = cfg_find(c->name);
        if (!d) {
            return ESP_ERR_NOT_FOUND;
        }
        app_config_t n = s_cfg;
        if (!cfg_set(&n, d, c->arg0)) {
            return ESP_ERR_INVALID_ARG;
        }
        portENTER_CRITICAL(&s_mux);
        s_cfg = n;
        portEXIT_CRITICAL(&s_mux);
        cfg_save(&s_cfg);
        if (d->sensor_param && s_st.state != APP_STATE_CALIBRATING) {
            calibrate(0);
        }
        return ESP_OK;
    }
    case APP_CMD_CONFIG_RESET:
        cfg_erase();
        portENTER_CRITICAL(&s_mux);
        cfg_defaults(&s_cfg);
        portEXIT_CRITICAL(&s_mux);
        calibrate(0);
        return ESP_OK;
    case APP_CMD_BLE_STOP:
        if (s_ble_on) {
            restart_with(true, s_forced_field, false);
        }
        return ESP_OK;
    case APP_CMD_RESET:
        rtc_invalidate();
        triglog_flush();
        esp_restart();
        return ESP_OK;
    case APP_CMD_SLEEP:
        restart_with(true, true, false);
        return ESP_OK;
    case APP_CMD_LED:
        led_set((led_color_t)c->arg0);
        vTaskDelay(pdMS_TO_TICKS(c->arg1 > 0 ? c->arg1 : 1000));
        led_set(LED_OFF);
        return ESP_OK;
    case APP_CMD_I2C_SCAN:
        tof_i2c_scan();
        return ESP_OK;
    case APP_CMD_TIME_SET: {
        uint32_t before = (uint32_t)wall_s();
        uint32_t now = (uint32_t)c->arg0;
        struct timeval tv = {.tv_sec = (time_t)now, .tv_usec = 0};
        settimeofday(&tv, NULL);
        s_calib_s += (int64_t)now - (int64_t)before; /* keep the baseline age */
        ev_rec_t r = {.t_s = before, .type = EV_REC_SYNC, .v = now};
        events_append(&r);
        return ESP_OK;
    }
    case APP_CMD_EVENTS_CLEAR:
        events_clear();
        publish_status();
        return ESP_OK;
    }
    return ESP_ERR_NOT_SUPPORTED;
}

static void handle_msg(app_msg_t *msg)
{
    esp_err_t r = handle_cmd(&msg->cmd);
    if (msg->result) {
        *msg->result = r;
    }
    if (msg->done) {
        xSemaphoreGive(msg->done);
    }
}

esp_err_t app_command(const app_cmd_t *cmd, bool wait)
{
    if (!s_q) {
        return ESP_ERR_INVALID_STATE;
    }
    app_msg_t msg = {.type = MSG_CMD, .cmd = *cmd};
    esp_err_t result = ESP_OK;
    if (wait) {
        msg.done = xSemaphoreCreateBinary();
        msg.result = &result;
        if (!msg.done) {
            return ESP_ERR_NO_MEM;
        }
    }
    if (xQueueSend(s_q, &msg, pdMS_TO_TICKS(100)) != pdTRUE) {
        if (msg.done) vSemaphoreDelete(msg.done);
        return ESP_ERR_TIMEOUT;
    }
    if (wait) {
        xSemaphoreTake(msg.done, portMAX_DELAY);
        vSemaphoreDelete(msg.done);
    }
    return result;
}

void app_get_status(app_status_t *out)
{
    portENTER_CRITICAL(&s_mux);
    *out = s_st;
    portEXIT_CRITICAL(&s_mux);
}

void app_get_config(app_config_t *out)
{
    portENTER_CRITICAL(&s_mux);
    *out = s_cfg;
    portEXIT_CRITICAL(&s_mux);
}

/* ---------------------------------------------------------------- watch (console task) */

void app_watch_begin(void)
{
    app_config_t c;
    app_status_t st;
    app_get_config(&c);
    app_get_status(&st);
    printf("@W,%" PRId64 ",%s\n", now_ms(), app_state_name(st.state));
    print_info(&c, st.present_mask);
    for (int i = 0; i < BOARD_TOF_COUNT; i++) {
        print_base(i, &st.base[i]);
    }
    s_watch = true;
}

void app_watch_end(void)
{
    s_watch = false;
}

void app_watch_beat(void)
{
    app_status_t st;
    app_get_status(&st);
    printf("@H,%" PRId64 ",%s,%u\n", now_ms(), app_state_name(st.state), st.active_mask);
}

const char *app_state_name(app_state_t s)
{
    switch (s) {
    case APP_STATE_READY: return "ready";
    case APP_STATE_CALIBRATING: return "calibrating";
    case APP_STATE_SERIES: return "series";
    case APP_STATE_WALKTEST: return "walktest";
    }
    return "?";
}

/* Walk test LED: on while a sensor sees something. 1 red, 2 green, 3 blue, 4 yellow, several white. */
static void live_led(void)
{
    static const led_color_t k_col[BOARD_TOF_COUNT] = {LED_RED, LED_GREEN, LED_BLUE, LED_YELLOW};
    int64_t now = now_ms();
    int64_t hold = 2 * s_cfg.inter_measurement_ms + 50;
    int n = 0;
    led_color_t c = LED_OFF;
    for (int i = 0; i < BOARD_TOF_COUNT; i++) {
        if (now - s_live_seen_ms[i] <= hold) {
            c = k_col[i];
            n++;
        }
    }
    if (n > 1) {
        c = LED_WHITE;
    }
    if (c != s_live_color) {
        s_live_color = c;
        led_set(c);
    }
}

/* ---------------------------------------------------------------- main loop */

static int64_t next_deadline(void)
{
    int64_t d = s_next_house_ms;
    if (s_st.state == APP_STATE_SERIES && s_series.next_ms < d) d = s_series.next_ms;
    if (s_st.state == APP_STATE_WALKTEST && s_walk_end_ms < d) d = s_walk_end_ms;
    if (s_cfg.keepalive_s > 0 && s_next_keepalive_ms < d) d = s_next_keepalive_ms;
    for (int i = 0; i < BOARD_TOF_COUNT; i++) {
        const det_track_t *t = &s_cnt.t[i];
        if (t->active && t->last_ms + s_cfg.count_gap_ms < d) d = t->last_ms + s_cfg.count_gap_ms;
    }
    return d;
}

static bool vbus_changed(void)
{
    if (s_forced_field || power_vbus() == s_vbus_boot) {
        return false;
    }
    vTaskDelay(pdMS_TO_TICKS(50)); /* debounce plugging */
    return power_vbus() != s_vbus_boot;
}

static void loop_once(void)
{
    const bool service = s_vbus_boot && !s_forced_field;
    int64_t now = now_ms();

    const bool series = s_st.state == APP_STATE_SERIES;
    if (s_st.state == APP_STATE_READY || s_st.state == APP_STATE_WALKTEST || (series && counting())) {
        for (int i = 0; i < BOARD_TOF_COUNT; i++) {
            if (armed(i) && tof_int_low(i)) {
                on_detection(i);
                if (!series && s_st.state == APP_STATE_SERIES) {
                    break; /* series started: the photo path cleared all interrupts */
                }
            }
        }
    }
    if (det_count_active(&s_cnt)) {
        det_ev_params_t ep = ev_params();
        int done;
        while ((done = det_count_due(&s_cnt, &ep, now_ms())) >= 0) {
            count_finish(done);
        }
    }
    now = now_ms();
    if (s_st.state == APP_STATE_WALKTEST) {
        live_led();
    }
    if (s_st.state == APP_STATE_WALKTEST && now >= s_walk_end_ms) {
        s_live_color = LED_OFF;
        led_set(LED_OFF);
        set_state(APP_STATE_READY);
        led_blink(LED_GREEN, 2, 150, 150);
        clear_all();
        publish_status();
        s_ble_window_end_ms = now + BLE_WINDOW_MS;
    }
    if (s_st.state == APP_STATE_SERIES && now >= s_series.next_ms) {
        series_step();
    }
    if (power_button()) {
        on_button();
    }
    if (vbus_changed()) {
        /* USB plugged: resume in service mode. USB unplugged: device is being placed -> setup. */
        restart_with(false, false, s_vbus_boot);
    }
    now = now_ms();
    if (now >= s_next_house_ms) {
        housekeeping();
    }
    if (s_cfg.keepalive_s > 0 && now >= s_next_keepalive_ms) {
        s_next_keepalive_ms = now + (int64_t)s_cfg.keepalive_s * 1000;
        if (s_st.state == APP_STATE_READY) {
            camera_focus(true);
            vTaskDelay(pdMS_TO_TICKS(200));
            camera_release();
        }
    }

    /* Field mode: switch BLE off after the setup window (restart, sensors keep running). */
    bool ble_window = false;
    if (!service && s_ble_on) {
        bool setup_done = s_st.state == APP_STATE_READY && s_ble_window_end_ms > 0;
        if (setup_done && (!ble_is_connected() || now >= s_ble_window_end_ms)) {
            restart_with(true, s_forced_field, false);
        }
        ble_window = true;
    }

    app_msg_t msg;
    if (service || ble_window || s_st.state == APP_STATE_WALKTEST || s_st.state == APP_STATE_CALIBRATING) {
        /* awake: poll the INT pins every tick (1 ms), commands from console / BLE */
        if (xQueueReceive(s_q, &msg, 1) == pdTRUE) {
            handle_msg(&msg);
        }
        return;
    }
    while (xQueueReceive(s_q, &msg, 0) == pdTRUE) {
        handle_msg(&msg);
    }

    /* Field mode: light sleep until a sensor interrupt, button, USB or deadline. */
    power_wake_t w = {.button = true, .vbus = !s_forced_field && !power_vbus()};
    if (s_st.state != APP_STATE_SERIES || counting()) {
        for (int i = 0; i < BOARD_TOF_COUNT; i++) {
            if (armed(i)) {
                if (tof_int_low(i)) {
                    return; /* pending detection, handle it right away */
                }
                w.gpio_low_mask |= 1ULL << tof_int_pin(i);
            }
        }
    }
    int64_t dl = next_deadline() - now_ms();
    if (dl <= 0) {
        return;
    }
    w.timer_us = dl * 1000;
    power_light_sleep(&w);
}

void app_run(void)
{
    s_q = xQueueCreate(8, sizeof(app_msg_t));
    led_init();
    camera_init();
    power_init();
    triglog_init();
    cfg_load(&s_cfg);

    esp_reset_reason_t rr = esp_reset_reason();
    bool resume = rr == ESP_RST_SW && rtc_valid();
    if (!resume) {
        memset(&s_rtc, 0, sizeof(s_rtc));
    }
    rtc_invalidate(); /* a crash during start-up must not loop on bad state */

    s_vbus_boot = power_vbus();
    s_forced_field = resume && s_rtc.forced_field;
    const bool service = s_vbus_boot && !s_forced_field;
    if (!service) {
        esp_log_level_set("*", ESP_LOG_WARN); /* nobody is listening, keep the fast path quiet */
    }

    ESP_ERROR_CHECK(tof_init());
    factory_load();
    events_init();
    det_count_init(&s_cnt, (uint16_t)(events_last_group() + 1));
    if (rr != ESP_RST_SW) { /* the device clock may have restarted at 0 */
        ev_rec_t br = {.t_s = (uint32_t)wall_s(), .type = EV_REC_BOOT, .sensor = (uint8_t)rr};
        events_append(&br);
    }

    uint8_t present = 0;
    if (resume) {
        present = tof_attach(s_rtc.present);
        if (present != s_rtc.present) {
            ESP_LOGW(TAG, "sensors changed after restart (0x%x -> 0x%x), full setup", s_rtc.present, present);
            resume = false;
        }
    }
    if (!resume) {
        present = tof_assign_addresses();
    }
    s_st.present_mask = present;
    s_st.service_mode = service;
    ESP_LOGI(TAG, "mode %s, sensors 0x%x, reset reason %d, %s", service ? "service" : "field", present, rr,
             resume ? "resume" : "cold start");

    if (service) {
        cmds_start();
    }
    if (!(resume && s_rtc.ble_off)) {
        s_ble_on = ble_start() == ESP_OK;
    }

    s_next_house_ms = now_ms() + (int64_t)s_cfg.temp_check_min * 60000;
    s_next_keepalive_ms = now_ms() + (int64_t)s_cfg.keepalive_s * 1000;

    if (present == 0) {
        led_blink(LED_RED, 5, 300, 300);
    }

    if (resume && !s_rtc.need_setup) {
        memcpy(s_st.base, s_rtc.base, sizeof(s_st.base));
        s_st.temp_base_c = s_rtc.temp_base_c;
        s_st.temp_c = s_rtc.temp_base_c;
        s_calib_s = s_rtc.calib_s;
        arm_all();
        set_state(APP_STATE_READY);
        s_ble_window_end_ms = now_ms() + BLE_WINDOW_MS;
        publish_status();
    } else {
        triglog_add(LOG_BOOT, present, (uint8_t)rr, 0, 0, 0);
        setup(true);
    }

    for (;;) {
        loop_once();
    }
}
