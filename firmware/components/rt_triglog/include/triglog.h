/*
 * Event log (accepted and rejected detections, calibrations, ...).
 * Kept in RAM (survives light sleep) and flushed to NVS in batches to save
 * flash writes. Entries not yet flushed are lost when the device is switched off.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define TRIGLOG_CAP 256

typedef enum {
    LOG_ACCEPTED = 1, /* photo taken (first of a series) */
    LOG_REJECTED,     /* interrupt, but validation failed -> no photo */
    LOG_SERIES,       /* follow-up photo of a series */
    LOG_WALKTEST,     /* detection during walk test */
    LOG_MANUAL,       /* trigger via console / BLE */
    LOG_CALIBRATED,   /* baseline measured (sensor = kind, distance = threshold) */
    LOG_REBASELINE,   /* new background after unchanged object */
    LOG_DRIFT,        /* re-init because of temperature change / age */
    LOG_BOOT,
    LOG_KIND_COUNT
} triglog_kind_t;

typedef enum { REJ_NONE = 0, REJ_STATUS, REJ_DISTANCE, REJ_I2C, REJ_CONFIRM } triglog_reason_t;

typedef struct __attribute__((packed)) {
    uint32_t t_s; /* seconds since power-on (approx., internal RC clock) */
    uint8_t kind;
    uint8_t sensor;
    uint8_t status;
    uint8_t reason; /* LOG_REJECTED: triglog_reason_t; LOG_ACCEPTED: ms from the first sample to the
                       shutter signal, 1..255 (0 = not measured, older firmware) */
    uint16_t distance_mm;
    uint16_t threshold_mm;
} triglog_entry_t;

void triglog_init(void);
void triglog_add(triglog_kind_t kind, uint8_t sensor, uint8_t status, uint8_t reason, uint16_t distance_mm,
                 uint16_t threshold_mm);
void triglog_flush(void);
size_t triglog_count(void);
/* idx 0 = oldest */
bool triglog_get(size_t idx, triglog_entry_t *e);
uint32_t triglog_total(triglog_kind_t kind);
void triglog_clear(void);
const char *triglog_kind_name(uint8_t kind);
const char *triglog_reason_name(uint8_t reason);
