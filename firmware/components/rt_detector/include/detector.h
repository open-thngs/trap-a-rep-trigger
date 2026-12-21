/*
 * Detection logic without hardware dependencies (unit tested on the host).
 *
 * Baseline: the mounting situation is unknown. Each sensor is classified from
 * a set of samples taken in the same measuring mode that is later used for
 * detection:
 *   GROUND   - ground reliably measured, threshold = low envelope - margin
 *   OPEN     - (almost) no target in range, threshold = max range
 *              (or just below the rare echoes that were seen)
 *   EDGE     - ground at the edge of the range, seen only sometimes,
 *              threshold = closest seen echo - margin
 *   UNSTABLE - too much spread (movement during calibration), conservative
 *              threshold = closest seen sample - margin, flagged for the user
 *   BLOCKED  - margin does not fit below the background, no detection
 * margin = max(min_margin, k * sigma, pct * mean) - derived from the measured noise.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define DET_MAX_SAMPLES 64

typedef enum {
    DET_KIND_NONE = 0, /* sensor missing / not calibrated */
    DET_KIND_GROUND,
    DET_KIND_OPEN,
    DET_KIND_EDGE,
    DET_KIND_UNSTABLE,
    DET_KIND_BLOCKED,
} det_kind_t;

typedef struct {
    uint8_t status; /* 0 = valid */
    uint16_t distance_mm;
} det_sample_t;

typedef struct {
    uint16_t min_margin_mm;
    uint16_t k_sigma_x10;    /* k * 10 */
    uint16_t margin_pct_x10; /* percent * 10 of the mean distance */
    uint16_t max_range_mm;
    uint16_t max_sd_x10;     /* max standard deviation (mm * 10) for GROUND */
    uint8_t ground_valid_pct;
    uint8_t open_valid_pct;
} det_params_t;

typedef struct {
    uint8_t kind;
    uint8_t valid_pct;
    uint16_t n_valid;
    uint16_t mean_mm;
    uint16_t sd_x10;
    uint16_t d_low_mm; /* 5 % quantile */
    uint16_t d_min_mm;
    uint16_t margin_mm;
    uint16_t threshold_mm; /* 0 = detection disabled */
} det_baseline_t;

void det_params_default(det_params_t *p);
void det_baseline_compute(const det_params_t *p, const det_sample_t *s, size_t n, det_baseline_t *out);
bool det_is_detection(const det_baseline_t *b, uint8_t status, uint16_t distance_mm);
const char *det_kind_name(uint8_t kind);

/* ---- Photo series while an animal stays in the area ---- */

typedef enum { SER_IDLE = 0, SER_ACTIVE, SER_PAUSED } det_ser_state_t;

typedef enum {
    SER_ACT_NONE = 0,   /* nothing to do, check again at next_ms */
    SER_ACT_TRIGGER,    /* take another photo */
    SER_ACT_REARM,      /* area is clear, back to normal detection */
    SER_ACT_REBASELINE, /* unchanged object for too long -> new background */
} det_ser_action_t;

typedef struct {
    uint32_t interval_ms;
    uint16_t max_count;     /* photos per series, then pause until area is clear */
    uint32_t stale_ms;      /* 0 = disabled */
    uint16_t stale_band_mm; /* "unchanged" = distance stays within this band */
} det_ser_params_t;

typedef struct {
    uint8_t state;
    uint8_t sensor;
    uint16_t count;
    int64_t still_since_ms; /* start of the current "unchanged" window */
    int64_t next_ms;
    uint16_t dmin, dmax;
} det_series_t;

/* Called after the first photo of a series was taken. */
void det_series_start(det_series_t *s, const det_ser_params_t *p, int64_t now_ms, uint8_t sensor, uint16_t dist);
/* Called at next_ms with the result of a presence check. */
det_ser_action_t det_series_check(det_series_t *s, const det_ser_params_t *p, int64_t now_ms, bool present,
                                  uint8_t sensor, uint16_t dist);
