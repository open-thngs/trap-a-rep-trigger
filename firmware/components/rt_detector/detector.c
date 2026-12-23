#include "detector.h"

#include <math.h>
#include <string.h>

void det_params_default(det_params_t *p)
{
    p->min_margin_mm = 3;
    p->k_sigma_x10 = 30;
    p->margin_pct_x10 = 0;
    p->max_range_mm = 1300;
    p->max_sd_x10 = 150;
    p->ground_valid_pct = 80;
    p->open_valid_pct = 10;
}

static void sort_u16(uint16_t *v, size_t n)
{
    for (size_t i = 1; i < n; i++) {
        uint16_t x = v[i];
        size_t j = i;
        while (j > 0 && v[j - 1] > x) {
            v[j] = v[j - 1];
            j--;
        }
        v[j] = x;
    }
}

void det_baseline_compute(const det_params_t *p, const det_sample_t *s, size_t n, det_baseline_t *out)
{
    uint16_t v[DET_MAX_SAMPLES];
    size_t nv = 0;

    memset(out, 0, sizeof(*out));
    if (n > DET_MAX_SAMPLES) {
        n = DET_MAX_SAMPLES;
    }
    for (size_t i = 0; i < n; i++) {
        if (s[i].status == 0 && s[i].distance_mm > 0) {
            v[nv++] = s[i].distance_mm;
        }
    }
    out->n_valid = (uint16_t)nv;
    out->valid_pct = (uint8_t)(n ? (nv * 100) / n : 0);

    if (nv == 0) {
        /* Nothing in range (e.g. pointing at the sky): any valid target triggers. */
        out->kind = DET_KIND_OPEN;
        out->threshold_mm = p->max_range_mm;
        return;
    }

    sort_u16(v, nv);
    double sum = 0;
    for (size_t i = 0; i < nv; i++) {
        sum += v[i];
    }
    double mean = sum / (double)nv;
    double var = 0;
    for (size_t i = 0; i < nv; i++) {
        double d = v[i] - mean;
        var += d * d;
    }
    double sd = sqrt(var / (double)nv);

    out->mean_mm = (uint16_t)lround(mean);
    out->sd_x10 = (uint16_t)lround(sd * 10.0);
    out->d_min_mm = v[0];
    out->d_low_mm = v[((nv - 1) * 5) / 100];

    double margin = p->min_margin_mm;
    double m_sigma = (p->k_sigma_x10 / 10.0) * sd;
    double m_pct = (p->margin_pct_x10 / 1000.0) * mean;
    if (m_sigma > margin) margin = m_sigma;
    if (m_pct > margin) margin = m_pct;
    out->margin_mm = (uint16_t)ceil(margin);

    uint16_t base;
    if (out->valid_pct <= p->open_valid_pct) {
        out->kind = DET_KIND_OPEN; /* rare echoes: stay below the closest one */
        base = out->d_min_mm;
    } else if (out->valid_pct >= p->ground_valid_pct) {
        if (out->sd_x10 > p->max_sd_x10) {
            out->kind = DET_KIND_UNSTABLE;
            base = out->d_min_mm;
        } else {
            out->kind = DET_KIND_GROUND;
            base = out->d_low_mm;
        }
    } else {
        out->kind = DET_KIND_EDGE;
        base = out->d_min_mm;
    }

    uint16_t thr = base > out->margin_mm ? (uint16_t)(base - out->margin_mm) : 0;
    if (thr > p->max_range_mm) {
        thr = p->max_range_mm;
    }
    out->threshold_mm = thr;
    if (thr == 0) {
        out->kind = DET_KIND_BLOCKED;
    }
}

bool det_is_detection(const det_baseline_t *b, uint8_t status, uint16_t distance_mm)
{
    return b->threshold_mm > 0 && status == 0 && distance_mm > 0 && distance_mm < b->threshold_mm;
}

const char *det_kind_name(uint8_t kind)
{
    switch (kind) {
    case DET_KIND_GROUND: return "ground";
    case DET_KIND_OPEN: return "open";
    case DET_KIND_EDGE: return "edge";
    case DET_KIND_UNSTABLE: return "unstable";
    case DET_KIND_BLOCKED: return "blocked";
    default: return "none";
    }
}

static void still_reset(det_series_t *s, int64_t now_ms, uint8_t sensor, uint16_t dist)
{
    s->sensor = sensor;
    s->still_since_ms = now_ms;
    s->dmin = dist;
    s->dmax = dist;
}

void det_series_start(det_series_t *s, const det_ser_params_t *p, int64_t now_ms, uint8_t sensor, uint16_t dist)
{
    s->state = SER_ACTIVE;
    s->count = 1;
    s->next_ms = now_ms + p->interval_ms;
    still_reset(s, now_ms, sensor, dist);
}

det_ser_action_t det_series_check(det_series_t *s, const det_ser_params_t *p, int64_t now_ms, bool present,
                                  uint8_t sensor, uint16_t dist)
{
    if (s->state == SER_IDLE) {
        return SER_ACT_NONE;
    }
    if (!present) {
        s->state = SER_IDLE;
        return SER_ACT_REARM;
    }

    /* Track whether the object is standing still (same sensor, distance within band). */
    if (sensor != s->sensor) {
        still_reset(s, now_ms, sensor, dist);
    } else {
        uint16_t lo = dist < s->dmin ? dist : s->dmin;
        uint16_t hi = dist > s->dmax ? dist : s->dmax;
        if (hi - lo > p->stale_band_mm) {
            still_reset(s, now_ms, sensor, dist); /* moved -> restart window */
        } else {
            s->dmin = lo;
            s->dmax = hi;
        }
    }
    if (p->stale_ms > 0 && now_ms - s->still_since_ms >= (int64_t)p->stale_ms) {
        s->state = SER_IDLE;
        return SER_ACT_REBASELINE;
    }

    s->next_ms = now_ms + p->interval_ms;
    if (s->state == SER_ACTIVE && s->count < p->max_count) {
        s->count++;
        return SER_ACT_TRIGGER;
    }
    s->state = SER_PAUSED;
    return SER_ACT_NONE;
}

/* ---------------------------------------------------------------- counting */

void det_count_init(det_counter_t *c, uint16_t first_group)
{
    memset(c, 0, sizeof(*c));
    c->next_group = first_group;
}

bool det_count_hit(det_counter_t *c, const det_ev_params_t *p, int64_t now_ms, uint8_t sensor, uint16_t dist,
                   uint16_t ground_mm)
{
    if (sensor >= DET_EV_SENSORS) {
        return false;
    }
    det_track_t *t = &c->t[sensor];
    if (!t->active) {
        memset(t, 0, sizeof(*t));
        t->active = true;
        t->start_ms = now_ms;
        t->min_dist_mm = dist;
        t->still_since_ms = now_ms;
        t->dmin = t->dmax = dist;
        /* same animal as a neighbour that sees something right now? */
        bool merged = false;
        for (int d = -1; d <= 1 && p->merge_ms > 0; d += 2) {
            int j = (int)sensor + d;
            if (j < 0 || j >= DET_EV_SENSORS) {
                continue;
            }
            const det_track_t *n = &c->t[j];
            if (n->active && now_ms - n->last_ms <= (int64_t)p->merge_ms) {
                t->group = n->group;
                merged = true;
                break;
            }
        }
        if (!merged) {
            t->group = c->next_group++;
            t->flags |= DET_EV_FLAG_FIRST;
        }
    }
    t->last_ms = now_ms;
    if (t->hits < UINT16_MAX) {
        t->hits++;
    }
    if (dist < t->min_dist_mm) {
        t->min_dist_mm = dist;
    }
    if (ground_mm > dist && ground_mm - dist > t->max_height_mm) {
        t->max_height_mm = (uint16_t)(ground_mm - dist);
    }

    /* standing still? */
    uint16_t lo = dist < t->dmin ? dist : t->dmin;
    uint16_t hi = dist > t->dmax ? dist : t->dmax;
    if (hi - lo > p->stale_band_mm) {
        t->still_since_ms = now_ms;
        t->dmin = t->dmax = dist;
    } else {
        t->dmin = lo;
        t->dmax = hi;
    }
    if (p->stale_ms > 0 && now_ms - t->still_since_ms >= (int64_t)p->stale_ms) {
        t->flags |= DET_EV_FLAG_STALE;
        t->still_since_ms = now_ms;
        return true;
    }
    return false;
}

int det_count_due(const det_counter_t *c, const det_ev_params_t *p, int64_t now_ms)
{
    for (int i = 0; i < DET_EV_SENSORS; i++) {
        if (c->t[i].active && now_ms - c->t[i].last_ms >= (int64_t)p->gap_ms) {
            return i;
        }
    }
    return -1;
}

void det_count_done(det_counter_t *c, uint8_t sensor)
{
    if (sensor < DET_EV_SENSORS) {
        c->t[sensor].active = false;
    }
}

bool det_count_active(const det_counter_t *c)
{
    for (int i = 0; i < DET_EV_SENSORS; i++) {
        if (c->t[i].active) {
            return true;
        }
    }
    return false;
}
