#include "triglog.h"

#include <string.h>
#include <sys/time.h>
#include "esp_log.h"
#include "nvs.h"

#define NS "triglog"
#define KEY "data"
#define VERSION 1
#define FLUSH_PENDING 32

typedef struct {
    uint32_t version;
    uint16_t head; /* next write position */
    uint16_t count;
    uint32_t totals[LOG_KIND_COUNT];
    triglog_entry_t e[TRIGLOG_CAP];
} store_t;

static store_t s_log;
static uint16_t s_pending;
static const char *TAG = "triglog";

void triglog_init(void)
{
    memset(&s_log, 0, sizeof(s_log));
    s_log.version = VERSION;
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) == ESP_OK) {
        size_t len = sizeof(s_log);
        if (nvs_get_blob(h, KEY, &s_log, &len) != ESP_OK || len != sizeof(s_log) || s_log.version != VERSION) {
            memset(&s_log, 0, sizeof(s_log));
            s_log.version = VERSION;
        }
        nvs_close(h);
    }
}

void triglog_add(triglog_kind_t kind, uint8_t sensor, uint8_t status, uint8_t reason, uint16_t distance_mm,
                 uint16_t threshold_mm)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    triglog_entry_t *e = &s_log.e[s_log.head];
    e->t_s = (uint32_t)tv.tv_sec;
    e->kind = (uint8_t)kind;
    e->sensor = sensor;
    e->status = status;
    e->reason = reason;
    e->distance_mm = distance_mm;
    e->threshold_mm = threshold_mm;
    s_log.head = (uint16_t)((s_log.head + 1) % TRIGLOG_CAP);
    if (s_log.count < TRIGLOG_CAP) {
        s_log.count++;
    }
    if (kind < LOG_KIND_COUNT) {
        s_log.totals[kind]++;
    }
    if (++s_pending >= FLUSH_PENDING) {
        triglog_flush();
    }
}

void triglog_flush(void)
{
    if (s_pending == 0) {
        return;
    }
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGE(TAG, "nvs_open failed");
        return;
    }
    if (nvs_set_blob(h, KEY, &s_log, sizeof(s_log)) == ESP_OK && nvs_commit(h) == ESP_OK) {
        s_pending = 0;
    }
    nvs_close(h);
}

size_t triglog_count(void)
{
    return s_log.count;
}

bool triglog_get(size_t idx, triglog_entry_t *e)
{
    if (idx >= s_log.count) {
        return false;
    }
    size_t oldest = (s_log.head + TRIGLOG_CAP - s_log.count) % TRIGLOG_CAP;
    *e = s_log.e[(oldest + idx) % TRIGLOG_CAP];
    return true;
}

uint32_t triglog_total(triglog_kind_t kind)
{
    return kind < LOG_KIND_COUNT ? s_log.totals[kind] : 0;
}

void triglog_clear(void)
{
    memset(&s_log, 0, sizeof(s_log));
    s_log.version = VERSION;
    s_pending = 1;
    triglog_flush();
}

const char *triglog_kind_name(uint8_t kind)
{
    static const char *names[] = {"?",        "accepted",   "rejected", "series", "walktest",
                                  "manual",   "calibrated", "rebaseline", "drift", "boot"};
    return kind < LOG_KIND_COUNT ? names[kind] : "?";
}

const char *triglog_reason_name(uint8_t reason)
{
    static const char *names[] = {"-", "status", "distance", "i2c", "confirm"};
    return reason <= REJ_CONFIRM ? names[reason] : "?";
}
