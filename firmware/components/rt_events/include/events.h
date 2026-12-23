/*
 * Event store for the counting mode: append-only ring on its own flash partition
 * ("events"). Every record is written immediately (16 bytes, no erase except
 * once per 255 records), so nothing is lost when the device is switched off.
 *
 * Time: the board has no 32 kHz crystal. Records store the device clock
 * (gettimeofday seconds). Setting the time writes a SYNC record (device time
 * before / true time); the export corrects drift linearly between two syncs.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    EV_REC_EVENT = 1, /* counted event */
    EV_REC_SYNC = 2,  /* time set: t_s = device time before, v = true time */
    EV_REC_BOOT = 3,  /* power-on: device clock restarted at 0 */
    EV_REC_EMPTY = 0xFF,
} ev_rec_type_t;

typedef struct __attribute__((packed)) {
    uint32_t t_s;        /* device time (s) of the start */
    uint8_t type;        /* ev_rec_type_t */
    uint8_t sensor;      /* EVENT: sensor 0..3; BOOT: reset reason */
    uint8_t flags;       /* EVENT: DET_EV_FLAG_* (FIRST = new animal) */
    uint8_t start_cs;    /* EVENT: start, hundredths of the second t_s */
    uint32_t v;          /* EVENT: duration ms, SYNC: true time (s) */
    uint8_t group;       /* EVENT: animal id (wraps), shared by merged neighbour events */
    uint8_t height_mm;   /* EVENT: max height above ground (saturates at 255), 0 = ground unknown */
    uint16_t min_dist_mm;
} ev_rec_t;

#define EV_FLAG_FIRST 0x02 /* same value as DET_EV_FLAG_FIRST */

_Static_assert(sizeof(ev_rec_t) == 16, "record size");

/* ---- time correction (pure, host tested) ---- */

typedef struct {
    uint32_t idx;    /* record index */
    uint32_t dev_s;  /* device time just before it was set */
    uint32_t true_s; /* time it was set to */
} ev_sync_t;

/*
 * True time of a record at index idx with device time t_dev.
 * syncs / boots: all SYNC and BOOT records in index order.
 * Returns false if no time reference exists for that boot period.
 */
bool ev_true_time(uint32_t idx, uint32_t t_dev, const ev_sync_t *syncs, size_t ns, const uint32_t *boots, size_t nb,
                  uint32_t *out);

/* ---- flash store (ESP-IDF) ---- */

int events_init(void); /* 0 = ok */
int events_append(const ev_rec_t *r);
size_t events_count(void);    /* records stored */
size_t events_capacity(void);
uint32_t events_counted(void); /* EVENT records stored (sensor events) */
uint32_t events_animals(void); /* EVENT records that started a new animal */
uint8_t events_last_group(void);
bool events_get(size_t idx, ev_rec_t *r); /* 0 = oldest */
/* Stable record number (1-based) of the record at idx. It keeps counting when the ring
 * drops its oldest sector and after events_clear(), so it identifies a record across exports. */
uint32_t events_nr(size_t idx);
/* Export mark (NVS): number of the last record already exported, 0 = never exported. */
uint32_t events_mark(void);
int events_set_mark(uint32_t nr);
int events_clear(void); /* numbering and export mark continue */
