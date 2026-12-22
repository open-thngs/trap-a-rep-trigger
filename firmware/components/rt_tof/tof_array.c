#include "tof_array.h"

#include <stdio.h>
#include <string.h>
#include "board.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "tof";

static const gpio_num_t k_xshut[BOARD_TOF_COUNT] = BOARD_TOF_XSHUT_PINS;
static const gpio_num_t k_int[BOARD_TOF_COUNT] = BOARD_TOF_INT_PINS;
static const uint8_t k_addr[BOARD_TOF_COUNT] = BOARD_TOF_ADDRS;
static const uint8_t k_im_off[BOARD_TOF_COUNT] = BOARD_TOF_IM_OFFSET_PCT;

typedef struct {
    vl53_t dev;
    bool open;
    bool factory_valid;
    int16_t offset_mm;
    uint16_t xtalk_kcps;
} sensor_t;

static i2c_master_bus_handle_t s_bus;
static sensor_t s_sen[BOARD_TOF_COUNT];

esp_err_t tof_init(void)
{
    i2c_master_bus_config_t bc = {
        .i2c_port = BOARD_I2C_PORT,
        .sda_io_num = BOARD_I2C_SDA,
        .scl_io_num = BOARD_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = false, /* 2.2k on the PCB */
    };
    esp_err_t err = i2c_new_master_bus(&bc, &s_bus);
    if (err != ESP_OK) {
        return err;
    }
    uint64_t int_mask = 0;
    for (int i = 0; i < BOARD_TOF_COUNT; i++) {
        int_mask |= 1ULL << k_int[i];
    }
    gpio_config_t io = {
        .pin_bit_mask = int_mask,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE, /* 10k on the PCB */
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    return gpio_config(&io);
}

static void xshut(int i, int level)
{
    gpio_set_level(k_xshut[i], level); /* set level first: no glitch when switching to output */
    gpio_set_direction(k_xshut[i], GPIO_MODE_OUTPUT);
    gpio_set_level(k_xshut[i], level);
}

static void close_sensor(int i)
{
    if (s_sen[i].open) {
        vl53_close(&s_sen[i].dev);
        s_sen[i].open = false;
    }
}

uint8_t tof_assign_addresses(void)
{
    uint8_t mask = 0;
    for (int i = 0; i < BOARD_TOF_COUNT; i++) {
        close_sensor(i);
        xshut(i, 0);
    }
    vTaskDelay(pdMS_TO_TICKS(10));

    for (int i = 0; i < BOARD_TOF_COUNT; i++) {
        xshut(i, 1);
        vTaskDelay(pdMS_TO_TICKS(5));
        vl53_t *d = &s_sen[i].dev;
        if (vl53_open(d, s_bus, VL53_DEFAULT_ADDR, BOARD_I2C_HZ) != ESP_OK) {
            xshut(i, 0);
            continue;
        }
        s_sen[i].open = true;
        uint16_t id = 0;
        if (vl53_wait_boot(d, 100) != ESP_OK || vl53_get_model_id(d, &id) != ESP_OK || id != VL53_MODEL_ID ||
            vl53_set_address(d, k_addr[i]) != ESP_OK || vl53_get_model_id(d, &id) != ESP_OK || id != VL53_MODEL_ID) {
            ESP_LOGW(TAG, "sensor %d not found (id 0x%04x)", i + 1, id);
            close_sensor(i);
            xshut(i, 0); /* keep a broken sensor off the bus */
            continue;
        }
        mask |= 1u << i;
        ESP_LOGI(TAG, "sensor %d at 0x%02x", i + 1, k_addr[i]);
    }
    return mask;
}

uint8_t tof_attach(uint8_t expected_mask)
{
    uint8_t mask = 0;
    for (int i = 0; i < BOARD_TOF_COUNT; i++) {
        if (!(expected_mask & (1u << i))) {
            continue;
        }
        xshut(i, 1);
        close_sensor(i);
        if (vl53_open(&s_sen[i].dev, s_bus, k_addr[i], BOARD_I2C_HZ) != ESP_OK) {
            continue;
        }
        s_sen[i].open = true;
        uint16_t id = 0;
        if (vl53_get_model_id(&s_sen[i].dev, &id) == ESP_OK && id == VL53_MODEL_ID) {
            mask |= 1u << i;
        } else {
            close_sensor(i);
        }
    }
    return mask;
}

esp_err_t tof_configure(int i, const tof_settings_t *s)
{
    vl53_t *d = &s_sen[i].dev;
    esp_err_t err = vl53_sensor_init(d);
    if (err == ESP_OK && s_sen[i].factory_valid) {
        err = vl53_set_offset(d, s_sen[i].offset_mm);
        if (err == ESP_OK) err = vl53_set_xtalk(d, s_sen[i].xtalk_kcps);
    }
    if (err == ESP_OK) err = vl53_set_macro_timing(d, s->macro_period);
    if (err == ESP_OK) err = vl53_set_sigma_threshold(d, s->sigma_mm);
    if (err == ESP_OK) err = vl53_set_signal_threshold(d, s->signal_kcps);
    if (err == ESP_OK) err = vl53_set_roi(d, s->roi);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "sensor %d configure failed: %s", i + 1, esp_err_to_name(err));
    }
    return err;
}

esp_err_t tof_arm(int i, const tof_settings_t *s, uint16_t threshold_mm)
{
    vl53_t *d = &s_sen[i].dev;
    esp_err_t err = vl53_stop(d);
    /* the sensor fires at distance <= its threshold, a detection is distance < threshold_mm */
    uint16_t int_mm = threshold_mm > 1 ? threshold_mm - 1 : threshold_mm;
    if (err == ESP_OK) err = vl53_set_interrupt(d, VL53_INT_LEVEL_LOW, int_mm, int_mm);
    if (err == ESP_OK) err = vl53_set_inter_measurement_us(d, (uint32_t)s->interval_ms * 10u * (100u + k_im_off[i]));
    if (err == ESP_OK) err = vl53_clear_interrupt(d);
    if (err == ESP_OK) err = vl53_start(d);
    return err;
}

esp_err_t tof_sample_mode(int i, uint16_t interval_ms)
{
    vl53_t *d = &s_sen[i].dev;
    esp_err_t err = vl53_stop(d);
    if (err == ESP_OK) err = vl53_set_interrupt(d, VL53_INT_NEW_SAMPLE, 0, 0);
    if (err == ESP_OK) err = vl53_set_inter_measurement_ms(d, interval_ms);
    if (err == ESP_OK) err = vl53_clear_interrupt(d);
    if (err == ESP_OK) err = vl53_start(d);
    return err;
}

esp_err_t tof_stop(int i)
{
    esp_err_t err = vl53_stop(&s_sen[i].dev);
    if (err == ESP_OK) {
        err = vl53_clear_interrupt(&s_sen[i].dev);
    }
    return err;
}

esp_err_t tof_clear(int i)
{
    return vl53_clear_interrupt(&s_sen[i].dev);
}

esp_err_t tof_read(int i, vl53_meas_t *m)
{
    return vl53_read(&s_sen[i].dev, m);
}

bool tof_int_low(int i)
{
    return gpio_get_level(k_int[i]) == 0;
}

gpio_num_t tof_int_pin(int i)
{
    return k_int[i];
}

esp_err_t tof_wait_sample(int i, uint32_t timeout_ms, vl53_meas_t *m)
{
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    while (!tof_int_low(i)) {
        if (esp_timer_get_time() > deadline) {
            return ESP_ERR_TIMEOUT;
        }
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    return tof_read(i, m);
}

esp_err_t tof_baseline(int i, const det_params_t *p, det_baseline_t *out)
{
    det_sample_t smp[TOF_BASELINE_SAMPLES];
    esp_err_t err = tof_sample_mode(i, TOF_BASELINE_IM_MS);
    if (err != ESP_OK) {
        return err;
    }
    int n = 0;
    for (int k = 0; k < TOF_BASELINE_SKIP + TOF_BASELINE_SAMPLES; k++) {
        vl53_meas_t m;
        err = tof_wait_sample(i, 300, &m);
        if (err != ESP_OK) {
            break;
        }
        tof_clear(i);
        if (k >= TOF_BASELINE_SKIP) {
            smp[n].status = m.status;
            smp[n].distance_mm = m.distance_mm;
            n++;
        }
    }
    tof_stop(i);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "sensor %d baseline: %s", i + 1, esp_err_to_name(err));
        return err;
    }
    det_baseline_compute(p, smp, (size_t)n, out);
    ESP_LOGI(TAG, "sensor %d: %s valid=%u%% mean=%u sd=%u.%u low=%u min=%u margin=%u -> threshold %u mm", i + 1,
             det_kind_name(out->kind), out->valid_pct, out->mean_mm, out->sd_x10 / 10, out->sd_x10 % 10,
             out->d_low_mm, out->d_min_mm, out->margin_mm, out->threshold_mm);
    return ESP_OK;
}

void tof_set_factory(int i, bool valid, int16_t offset_mm, uint16_t xtalk_kcps)
{
    s_sen[i].factory_valid = valid;
    s_sen[i].offset_mm = offset_mm;
    s_sen[i].xtalk_kcps = xtalk_kcps;
}

/* Collects valid samples in sample mode. Returns number of valid samples. */
static int collect(int i, int n, uint32_t *sum_d, uint32_t *sum_sig, uint32_t *sum_spad)
{
    int valid = 0;
    *sum_d = *sum_sig = *sum_spad = 0;
    if (tof_sample_mode(i, TOF_BASELINE_IM_MS) != ESP_OK) {
        return 0;
    }
    for (int k = 0; k < n + TOF_BASELINE_SKIP; k++) {
        vl53_meas_t m;
        if (tof_wait_sample(i, 300, &m) != ESP_OK) {
            break;
        }
        tof_clear(i);
        if (k >= TOF_BASELINE_SKIP && m.status == 0 && m.spad_nb > 0) {
            *sum_d += m.distance_mm;
            *sum_sig += m.signal_kcps;
            *sum_spad += m.spad_nb;
            valid++;
        }
    }
    tof_stop(i);
    return valid;
}

bool tof_get_factory(int i, int16_t *offset_mm, uint16_t *xtalk_kcps)
{
    *offset_mm = s_sen[i].offset_mm;
    *xtalk_kcps = s_sen[i].xtalk_kcps;
    return s_sen[i].factory_valid;
}

#define CAL_SAMPLES 32

esp_err_t tof_cal_offset(int i, uint16_t target_mm, int16_t *offset_mm, uint16_t *measured_mm)
{
    vl53_t *d = &s_sen[i].dev;
    uint32_t sd, ss, sp;

    /* ST ULD algorithm: measure without offset and crosstalk, correct to target. */
    if (vl53_set_offset(d, 0) != ESP_OK || vl53_set_xtalk(d, 0) != ESP_OK) {
        return ESP_FAIL;
    }
    int v = collect(i, CAL_SAMPLES, &sd, &ss, &sp);
    if (v < CAL_SAMPLES / 2) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    int avg = (int)((sd + (uint32_t)v / 2) / (uint32_t)v);
    *measured_mm = (uint16_t)avg;
    *offset_mm = (int16_t)((int)target_mm - avg);
    if (vl53_set_offset(d, *offset_mm) != ESP_OK) {
        return ESP_FAIL;
    }
    tof_set_factory(i, true, *offset_mm, 0);
    return ESP_OK;
}

esp_err_t tof_cal_xtalk(int i, uint16_t target_mm, uint16_t *xtalk_kcps, uint16_t *measured_mm)
{
    vl53_t *d = &s_sen[i].dev;
    uint32_t sd, ss, sp;

    /* ST ULD algorithm: with offset, without crosstalk: xtalk = (1 - d/target) * signal/spads. */
    if (vl53_set_offset(d, s_sen[i].offset_mm) != ESP_OK || vl53_set_xtalk(d, 0) != ESP_OK) {
        return ESP_FAIL;
    }
    int v = collect(i, CAL_SAMPLES, &sd, &ss, &sp);
    if (v < CAL_SAMPLES / 2 || sp == 0) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    float avg_d = (float)sd / (float)v;
    *measured_mm = (uint16_t)(avg_d + 0.5f);
    float xt = (1.0f - avg_d / (float)target_mm) * ((float)ss / (float)sp);
    if (xt < 0) xt = 0;
    if (xt > 127) xt = 127;
    *xtalk_kcps = (uint16_t)(xt + 0.5f);
    if (vl53_set_xtalk(d, *xtalk_kcps) != ESP_OK) {
        return ESP_FAIL;
    }
    tof_set_factory(i, true, s_sen[i].offset_mm, *xtalk_kcps);
    return ESP_OK;
}

void tof_i2c_scan(void)
{
    printf("I2C devices:");
    int found = 0;
    for (uint16_t a = 0x08; a < 0x78; a++) {
        if (i2c_master_probe(s_bus, a, 20) == ESP_OK) {
            printf(" 0x%02x", a);
            found++;
        }
    }
    printf(found ? "\n" : " none\n");
}
