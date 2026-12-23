/*
 * Minimal VL53L4CD driver for the ST "ultra low power" (ULP) mode.
 *
 * Register sequences follow ST STSW-IMG034 (AN5870) as ported in the
 * vl53l4cd-ulp crate (MIT OR Apache-2.0). Offset/crosstalk registers follow
 * the ST ultra lite driver (STSW-IMG026).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "driver/i2c_master.h"
#include "esp_err.h"

#define VL53_DEFAULT_ADDR 0x29
#define VL53_MODEL_ID 0xEBAA

typedef enum {
    VL53_INT_LEVEL_LOW = 0x00,  /* distance < threshold_low (valid target) */
    VL53_INT_LEVEL_HIGH = 0x01,
    VL53_INT_OUT_OF_WINDOW = 0x02,
    VL53_INT_IN_WINDOW = 0x03,
    VL53_INT_NEW_SAMPLE = 0x20, /* every measurement, valid or not */
} vl53_int_mode_t;

typedef struct {
    i2c_master_bus_handle_t bus;
    i2c_master_dev_handle_t dev;
    uint32_t scl_hz;
    uint8_t addr;
} vl53_t;

typedef struct {
    uint8_t status;        /* 0 = valid, see ST range status codes */
    uint16_t distance_mm;
    uint16_t sigma_mm;
    uint16_t signal_kcps;
    uint16_t ambient_kcps;
    uint16_t spad_nb;
} vl53_meas_t;

esp_err_t vl53_open(vl53_t *s, i2c_master_bus_handle_t bus, uint8_t addr, uint32_t scl_hz);
void vl53_close(vl53_t *s);
esp_err_t vl53_set_address(vl53_t *s, uint8_t new_addr);
esp_err_t vl53_get_model_id(vl53_t *s, uint16_t *id);
esp_err_t vl53_wait_boot(vl53_t *s, uint32_t timeout_ms);

/* Full ULP initialisation (boot wait, default config, VHV). Takes ~25 ms. */
esp_err_t vl53_sensor_init(vl53_t *s);

esp_err_t vl53_data_ready(vl53_t *s, bool *ready);
esp_err_t vl53_clear_interrupt(vl53_t *s);
esp_err_t vl53_start(vl53_t *s);
esp_err_t vl53_stop(vl53_t *s);
/* Reads the result block of the last measurement in one burst (~0.5 ms @400 kHz). */
esp_err_t vl53_read(vl53_t *s, vl53_meas_t *m);

esp_err_t vl53_set_macro_timing(vl53_t *s, uint16_t macro_period);      /* 1..255 */
esp_err_t vl53_set_inter_measurement_ms(vl53_t *s, uint32_t ms);       /* 10..60000 */
esp_err_t vl53_set_inter_measurement_us(vl53_t *s, uint32_t us);       /* 10000..70000000 */
esp_err_t vl53_set_roi(vl53_t *s, uint8_t width);                      /* 4..16 */
esp_err_t vl53_set_interrupt(vl53_t *s, vl53_int_mode_t mode, uint16_t low_mm, uint16_t high_mm);
esp_err_t vl53_set_signal_threshold(vl53_t *s, uint16_t kcps);         /* 1..16383 */
esp_err_t vl53_set_sigma_threshold(vl53_t *s, uint16_t mm);            /* 1..16383 */
esp_err_t vl53_set_offset(vl53_t *s, int16_t offset_mm);
esp_err_t vl53_set_xtalk(vl53_t *s, uint16_t xtalk_kcps);              /* 0..127 */
