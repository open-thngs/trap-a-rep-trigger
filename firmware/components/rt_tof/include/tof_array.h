/* The four VL53L4CD sensors: addressing, configuration, baseline, arming. */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "detector.h"
#include "driver/gpio.h"
#include "esp_err.h"
#include "vl53l4cd_ulp.h"

#define TOF_BASELINE_SAMPLES 32
#define TOF_BASELINE_SKIP 3
#define TOF_BASELINE_IM_MS 30

typedef struct {
    uint16_t interval_ms;
    uint16_t macro_period;
    uint16_t sigma_mm;
    uint16_t signal_kcps;
    uint8_t roi;
} tof_settings_t;

esp_err_t tof_init(void);
/* XSHUT sequence: all off, then one by one on + new address. Returns mask of found sensors. */
uint8_t tof_assign_addresses(void);
/* Re-attach to sensors that kept their address (software restart). Returns verified mask. */
uint8_t tof_attach(uint8_t expected_mask);

/* ULP init + factory calibration + thresholds. Leaves the sensor stopped. */
esp_err_t tof_configure(int i, const tof_settings_t *s);
/* Detection mode: interrupt only for a valid target closer than threshold_mm. */
esp_err_t tof_arm(int i, const tof_settings_t *s, uint16_t threshold_mm);
/* Sample mode: interrupt on every measurement. */
esp_err_t tof_sample_mode(int i, uint16_t interval_ms);
esp_err_t tof_stop(int i);
esp_err_t tof_clear(int i);
esp_err_t tof_read(int i, vl53_meas_t *m);
bool tof_int_low(int i);
gpio_num_t tof_int_pin(int i);
/* Waits for the INT pin (polling) and reads the measurement (interrupt not cleared). */
esp_err_t tof_wait_sample(int i, uint32_t timeout_ms, vl53_meas_t *m);

/* Collects samples in sample mode (other sensors must be stopped) and classifies the background. */
esp_err_t tof_baseline(int i, const det_params_t *p, det_baseline_t *out);

void tof_set_factory(int i, bool valid, int16_t offset_mm, uint16_t xtalk_kcps);
bool tof_get_factory(int i, int16_t *offset_mm, uint16_t *xtalk_kcps);
/* Step 1 (ST order): offset against a target at target_mm (ST: 100 mm). Resets crosstalk to 0.
 * measured_mm: mean distance before the correction. */
esp_err_t tof_cal_offset(int i, uint16_t target_mm, int16_t *offset_mm, uint16_t *measured_mm);
/* Step 2: cover glass crosstalk, keeps the offset. Target at the distance where the sensor starts to
 * read too short because of the glass (e.g. 300..600 mm). measured_mm: mean before the correction. */
esp_err_t tof_cal_xtalk(int i, uint16_t target_mm, uint16_t *xtalk_kcps, uint16_t *measured_mm);

void tof_i2c_scan(void);
