#include "vl53l4cd_ulp.h"

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "vl53_ulp_config.inc"

#define I2C_TIMEOUT_MS 50

#define REG_I2C_ADDR 0x0001
#define REG_VHV_LOOP_BOUND 0x0008
#define REG_XTALK_PLANE_OFFSET 0x0016
#define REG_XTALK_X_GRADIENT 0x0018
#define REG_XTALK_Y_GRADIENT 0x001A
#define REG_RANGE_OFFSET 0x001E
#define REG_INNER_OFFSET 0x0020
#define REG_OUTER_OFFSET 0x0022
#define REG_CONFIG_START 0x002D
#define REG_GPIO_HV_MUX_CTRL 0x0030
#define REG_GPIO_TIO_HV_STATUS 0x0031
#define REG_SYSTEM_INTERRUPT 0x0046
#define REG_RANGE_CONFIG_A 0x005E
#define REG_RANGE_CONFIG_B 0x0061
#define REG_SIGMA_THRESH 0x0064
#define REG_MIN_COUNT_RATE 0x0066
#define REG_INTERMEASUREMENT 0x006C
#define REG_THRESH_HIGH 0x0072
#define REG_THRESH_LOW 0x0074
#define REG_INT_CLEAR 0x0086
#define REG_SYSTEM_START 0x0087
#define REG_RESULT_BLOCK 0x0089 /* 0x89..0x97 */
#define REG_OSC_CALIBRATE 0x00DE
#define REG_FW_SYSTEM_STATUS 0x00E5
#define REG_MODEL_ID 0x010F
#define REG_ROI_DEFAULT 0x013E

/* Maps the raw range status to the ST ULD/ULP status codes (0 = valid). */
static const uint8_t STATUS_RTN[24] = {255, 255, 255, 5,   2,   4,   1,  7,  3, 0, 255, 255,
                                       9,   13,  255, 255, 255, 255, 10, 6,  255, 255, 11, 12};

static esp_err_t wr(vl53_t *s, uint16_t reg, const uint8_t *data, size_t len)
{
    uint8_t buf[2 + 96];
    if (len > sizeof(buf) - 2) {
        return ESP_ERR_INVALID_SIZE;
    }
    buf[0] = (uint8_t)(reg >> 8);
    buf[1] = (uint8_t)(reg & 0xFF);
    memcpy(&buf[2], data, len);
    return i2c_master_transmit(s->dev, buf, len + 2, I2C_TIMEOUT_MS);
}

static esp_err_t rd(vl53_t *s, uint16_t reg, uint8_t *data, size_t len)
{
    uint8_t r[2] = {(uint8_t)(reg >> 8), (uint8_t)(reg & 0xFF)};
    return i2c_master_transmit_receive(s->dev, r, 2, data, len, I2C_TIMEOUT_MS);
}

static esp_err_t wr8(vl53_t *s, uint16_t reg, uint8_t v)
{
    return wr(s, reg, &v, 1);
}

static esp_err_t wr16(vl53_t *s, uint16_t reg, uint16_t v)
{
    uint8_t b[2] = {(uint8_t)(v >> 8), (uint8_t)v};
    return wr(s, reg, b, 2);
}

static esp_err_t wr32(vl53_t *s, uint16_t reg, uint32_t v)
{
    uint8_t b[4] = {(uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v};
    return wr(s, reg, b, 4);
}

static esp_err_t rd8(vl53_t *s, uint16_t reg, uint8_t *v)
{
    return rd(s, reg, v, 1);
}

static esp_err_t rd16(vl53_t *s, uint16_t reg, uint16_t *v)
{
    uint8_t b[2];
    esp_err_t err = rd(s, reg, b, 2);
    if (err == ESP_OK) {
        *v = (uint16_t)((b[0] << 8) | b[1]);
    }
    return err;
}

static esp_err_t add_dev(vl53_t *s)
{
    i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = s->addr,
        .scl_speed_hz = s->scl_hz,
    };
    return i2c_master_bus_add_device(s->bus, &cfg, &s->dev);
}

esp_err_t vl53_open(vl53_t *s, i2c_master_bus_handle_t bus, uint8_t addr, uint32_t scl_hz)
{
    memset(s, 0, sizeof(*s));
    s->bus = bus;
    s->addr = addr;
    s->scl_hz = scl_hz;
    return add_dev(s);
}

void vl53_close(vl53_t *s)
{
    if (s->dev) {
        i2c_master_bus_rm_device(s->dev);
        s->dev = NULL;
    }
}

esp_err_t vl53_set_address(vl53_t *s, uint8_t new_addr)
{
    esp_err_t err = wr8(s, REG_I2C_ADDR, new_addr);
    if (err != ESP_OK) {
        return err;
    }
    vTaskDelay(pdMS_TO_TICKS(1));
    vl53_close(s);
    s->addr = new_addr;
    return add_dev(s);
}

esp_err_t vl53_get_model_id(vl53_t *s, uint16_t *id)
{
    return rd16(s, REG_MODEL_ID, id);
}

esp_err_t vl53_wait_boot(vl53_t *s, uint32_t timeout_ms)
{
    for (uint32_t t = 0; t < timeout_ms; t++) {
        uint8_t st = 0;
        if (rd8(s, REG_FW_SYSTEM_STATUS, &st) == ESP_OK && st == 0x03) {
            return ESP_OK;
        }
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    return ESP_ERR_TIMEOUT;
}

esp_err_t vl53_sensor_init(vl53_t *s)
{
    esp_err_t err = vl53_wait_boot(s, 1000);
    if (err != ESP_OK) {
        return err;
    }
    err = wr(s, REG_CONFIG_START, VL53_ULP_DEFAULT_CONFIG, sizeof(VL53_ULP_DEFAULT_CONFIG));
    if (err != ESP_OK) {
        return err;
    }
    /* Start VHV and wait for the first (calibration) sample */
    err = wr8(s, REG_SYSTEM_START, 0x40);
    if (err != ESP_OK) {
        return err;
    }
    bool ready = false;
    for (int i = 0; i < 1000 && !ready; i++) {
        err = vl53_data_ready(s, &ready);
        if (err != ESP_OK) {
            return err;
        }
        if (!ready) {
            vTaskDelay(pdMS_TO_TICKS(1));
        }
    }
    if (!ready) {
        return ESP_ERR_TIMEOUT;
    }
    if ((err = vl53_clear_interrupt(s)) != ESP_OK) return err;
    if ((err = vl53_stop(s)) != ESP_OK) return err;
    if ((err = wr8(s, REG_VHV_LOOP_BOUND, 0x09)) != ESP_OK) return err;
    if ((err = wr8(s, 0x000B, 0x00)) != ESP_OK) return err;
    if ((err = wr16(s, 0x0024, 0x0500)) != ESP_OK) return err;
    if ((err = wr8(s, 0x0081, 0x8A)) != ESP_OK) return err;
    if ((err = wr8(s, 0x004B, 0x03)) != ESP_OK) return err;
    return vl53_set_inter_measurement_ms(s, 1000);
}

esp_err_t vl53_data_ready(vl53_t *s, bool *ready)
{
    uint8_t mux = 0, st = 0;
    esp_err_t err = rd8(s, REG_GPIO_HV_MUX_CTRL, &mux);
    if (err == ESP_OK) {
        err = rd8(s, REG_GPIO_TIO_HV_STATUS, &st);
    }
    if (err == ESP_OK) {
        uint8_t pol = (mux & 0x10) ? 0 : 1;
        *ready = ((st & 0x01) == pol);
    }
    return err;
}

esp_err_t vl53_clear_interrupt(vl53_t *s)
{
    return wr8(s, REG_INT_CLEAR, 0x01);
}

esp_err_t vl53_start(vl53_t *s)
{
    return wr8(s, REG_SYSTEM_START, 0x40);
}

esp_err_t vl53_stop(vl53_t *s)
{
    return wr8(s, REG_SYSTEM_START, 0x00);
}

esp_err_t vl53_read(vl53_t *s, vl53_meas_t *m)
{
    uint8_t b[15]; /* 0x89 .. 0x97 */
    esp_err_t err = rd(s, REG_RESULT_BLOCK, b, sizeof(b));
    if (err != ESP_OK) {
        return err;
    }
    uint8_t raw = b[0] & 0x1F;
    m->status = raw < 24 ? STATUS_RTN[raw] : raw;
    m->spad_nb = (uint16_t)(((b[3] << 8) | b[4]) / 256);      /* 0x8C */
    m->signal_kcps = (uint16_t)(((b[5] << 8) | b[6]) * 8);    /* 0x8E */
    m->ambient_kcps = (uint16_t)(((b[7] << 8) | b[8]) * 8);   /* 0x90 */
    m->sigma_mm = (uint16_t)(((b[9] << 8) | b[10]) / 4);      /* 0x92 */
    m->distance_mm = (uint16_t)((b[13] << 8) | b[14]);        /* 0x96 */
    return ESP_OK;
}

esp_err_t vl53_set_macro_timing(vl53_t *s, uint16_t macro_period)
{
    if (macro_period < 1 || macro_period > 255) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = wr16(s, REG_RANGE_CONFIG_A, macro_period);
    if (err == ESP_OK) {
        err = wr16(s, REG_RANGE_CONFIG_B, (uint16_t)(macro_period + 1));
    }
    return err;
}

esp_err_t vl53_set_inter_measurement_ms(vl53_t *s, uint32_t ms)
{
    if (ms < 10 || ms > 60000) {
        return ESP_ERR_INVALID_ARG;
    }
    return vl53_set_inter_measurement_us(s, ms * 1000);
}

esp_err_t vl53_set_inter_measurement_us(vl53_t *s, uint32_t us)
{
    if (us < 10000 || us > 70000000) {
        return ESP_ERR_INVALID_ARG;
    }
    uint16_t pll = 0;
    esp_err_t err = rd16(s, REG_OSC_CALIBRATE, &pll);
    if (err != ESP_OK) {
        return err;
    }
    pll &= 0x3FF;
    uint32_t val = (uint32_t)(1.055 * (double)us / 1000.0 * (double)pll);
    return wr32(s, REG_INTERMEASUREMENT, val);
}

esp_err_t vl53_set_roi(vl53_t *s, uint8_t width)
{
    if (width < 4 || width > 16) {
        return ESP_ERR_INVALID_ARG;
    }
    uint8_t tmp = 0;
    esp_err_t err = rd8(s, REG_ROI_DEFAULT, &tmp);
    if (err != ESP_OK) {
        return err;
    }
    if (width > 10) {
        tmp = 199;
    }
    err = wr8(s, 0x007F, tmp);
    if (err == ESP_OK) {
        err = wr8(s, 0x0080, (uint8_t)(((width - 1) << 4) | (width - 1)));
    }
    return err;
}

esp_err_t vl53_set_interrupt(vl53_t *s, vl53_int_mode_t mode, uint16_t low_mm, uint16_t high_mm)
{
    esp_err_t err = wr8(s, REG_SYSTEM_INTERRUPT, (uint8_t)mode);
    if (err == ESP_OK) err = wr16(s, REG_THRESH_HIGH, high_mm);
    if (err == ESP_OK) err = wr16(s, REG_THRESH_LOW, low_mm);
    return err;
}

esp_err_t vl53_set_signal_threshold(vl53_t *s, uint16_t kcps)
{
    if (kcps < 1 || kcps > 16383) {
        return ESP_ERR_INVALID_ARG;
    }
    return wr16(s, REG_MIN_COUNT_RATE, (uint16_t)(kcps >> 3));
}

esp_err_t vl53_set_sigma_threshold(vl53_t *s, uint16_t mm)
{
    if (mm < 1 || mm > 16383) {
        return ESP_ERR_INVALID_ARG;
    }
    return wr16(s, REG_SIGMA_THRESH, (uint16_t)(mm << 2));
}

esp_err_t vl53_set_offset(vl53_t *s, int16_t offset_mm)
{
    esp_err_t err = wr16(s, REG_RANGE_OFFSET, (uint16_t)(offset_mm * 4));
    if (err == ESP_OK) err = wr16(s, REG_INNER_OFFSET, 0);
    if (err == ESP_OK) err = wr16(s, REG_OUTER_OFFSET, 0);
    return err;
}

esp_err_t vl53_set_xtalk(vl53_t *s, uint16_t xtalk_kcps)
{
    if (xtalk_kcps > 127) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = wr16(s, REG_XTALK_X_GRADIENT, 0);
    if (err == ESP_OK) err = wr16(s, REG_XTALK_Y_GRADIENT, 0);
    if (err == ESP_OK) err = wr16(s, REG_XTALK_PLANE_OFFSET, (uint16_t)(xtalk_kcps << 9));
    return err;
}
