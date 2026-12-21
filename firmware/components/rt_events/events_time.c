#include "events.h"

bool ev_true_time(uint32_t idx, uint32_t t_dev, const ev_sync_t *syncs, size_t ns, const uint32_t *boots, size_t nb,
                  uint32_t *out)
{
    /* boot period of this record: [last boot <= idx, next boot > idx) */
    uint32_t seg_start = 0, seg_end = UINT32_MAX;
    for (size_t i = 0; i < nb; i++) {
        if (boots[i] <= idx) {
            seg_start = boots[i];
        } else {
            seg_end = boots[i];
            break;
        }
    }
    const ev_sync_t *prev = NULL, *next = NULL;
    for (size_t i = 0; i < ns; i++) {
        if (syncs[i].idx < seg_start || syncs[i].idx >= seg_end) {
            continue;
        }
        if (syncs[i].idx < idx) {
            prev = &syncs[i];
        } else if (!next) {
            next = &syncs[i];
        }
    }
    if (prev && next) {
        /* after prev the clock showed true time; at next it was off by (next.true - next.dev) */
        double dev_el = (double)next->dev_s - (double)prev->true_s;
        double true_el = (double)next->true_s - (double)prev->true_s;
        double k = dev_el > 0 ? true_el / dev_el : 1.0;
        *out = (uint32_t)((double)prev->true_s + ((double)t_dev - (double)prev->true_s) * k + 0.5);
        return true;
    }
    if (next) {
        *out = (uint32_t)((int64_t)t_dev + ((int64_t)next->true_s - (int64_t)next->dev_s));
        return true;
    }
    if (prev) {
        *out = t_dev;
        return true;
    }
    return false;
}
