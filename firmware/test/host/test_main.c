/*
 * Host unit tests for the hardware independent logic (detector, config table).
 *   gcc -std=c17 -Wall -Wextra -I../../components/rt_detector/include -I../../components/rt_config/include \
 *       test_main.c ../../components/rt_detector/detector.c ../../components/rt_config/config_table.c -lm -o test
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "config.h"
#include "detector.h"
#include "events.h"

static int s_fail, s_run;

#define CHECK(cond)                                                          \
    do {                                                                     \
        s_run++;                                                             \
        if (!(cond)) {                                                       \
            s_fail++;                                                        \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);           \
        }                                                                    \
    } while (0)

/* deterministic noise generator */
static uint32_t s_rng = 12345;
static int noise(int amp)
{
    s_rng = s_rng * 1103515245u + 12345u;
    return (int)((s_rng >> 16) % (uint32_t)(2 * amp + 1)) - amp;
}

static void fill(det_sample_t *s, int n, int mean, int amp, int valid_every)
{
    for (int i = 0; i < n; i++) {
        bool valid = valid_every > 0 && (i % valid_every) == 0;
        s[i].status = valid ? 0 : 255;
        s[i].distance_mm = valid ? (uint16_t)(mean + noise(amp)) : 0;
    }
}

static void test_ground_close(void)
{
    det_params_t p;
    det_params_default(&p);
    det_sample_t s[32];
    fill(s, 32, 30, 1, 1); /* ground at 3 cm, +-1 mm noise */
    det_baseline_t b;
    det_baseline_compute(&p, s, 32, &b);
    CHECK(b.kind == DET_KIND_GROUND);
    CHECK(b.margin_mm >= 3 && b.margin_mm <= 4);
    CHECK(b.threshold_mm >= 25 && b.threshold_mm <= 27);
    /* a 5 mm high animal at 30 mm ground -> 25 mm is detected... */
    CHECK(det_is_detection(&b, 0, 30 - 6));
    /* ...ground noise is not */
    for (int i = 0; i < 32; i++) {
        CHECK(!det_is_detection(&b, 0, s[i].distance_mm));
    }
    /* invalid status never triggers */
    CHECK(!det_is_detection(&b, 4, 10));
    CHECK(!det_is_detection(&b, 0, 0));
}

static void test_margin_grows_with_noise(void)
{
    det_params_t p;
    det_params_default(&p);
    det_sample_t s[32];
    det_baseline_t quiet, noisy;
    fill(s, 32, 600, 2, 1);
    det_baseline_compute(&p, s, 32, &quiet);
    fill(s, 32, 600, 20, 1);
    det_baseline_compute(&p, s, 32, &noisy);
    CHECK(quiet.kind == DET_KIND_GROUND && noisy.kind == DET_KIND_GROUND);
    CHECK(noisy.margin_mm > quiet.margin_mm);
    CHECK(noisy.margin_mm >= 30); /* 3 * sd(uniform +-20) ~ 35 */
    for (int i = 0; i < 32; i++) {
        CHECK(!det_is_detection(&noisy, 0, s[i].distance_mm));
    }
}

static void test_open(void)
{
    det_params_t p;
    det_params_default(&p);
    det_sample_t s[32];
    det_baseline_t b;
    fill(s, 32, 0, 0, 0); /* nothing valid: pointing at the sky */
    det_baseline_compute(&p, s, 32, &b);
    CHECK(b.kind == DET_KIND_OPEN);
    CHECK(b.threshold_mm == p.max_range_mm);
    CHECK(det_is_detection(&b, 0, 400)); /* a hand */
    CHECK(!det_is_detection(&b, 0, p.max_range_mm));

    /* rare far echoes (1 of 16 valid) -> open, but below the closest echo */
    fill(s, 32, 1100, 10, 16);
    det_baseline_compute(&p, s, 32, &b);
    CHECK(b.kind == DET_KIND_OPEN);
    CHECK(b.threshold_mm < b.d_min_mm);
    for (int i = 0; i < 32; i++) {
        CHECK(!det_is_detection(&b, s[i].status, s[i].distance_mm));
    }
}

static void test_edge(void)
{
    det_params_t p;
    det_params_default(&p);
    det_sample_t s[32];
    det_baseline_t b;
    fill(s, 32, 1150, 15, 2); /* 50 % valid: ground at the edge of the range */
    det_baseline_compute(&p, s, 32, &b);
    CHECK(b.kind == DET_KIND_EDGE);
    CHECK(b.threshold_mm < b.d_min_mm);
    /* sporadic ground echoes must not trigger */
    for (int i = 0; i < 32; i++) {
        CHECK(!det_is_detection(&b, s[i].status, s[i].distance_mm));
    }
    CHECK(det_is_detection(&b, 0, 900));
}

static void test_unstable_and_blocked(void)
{
    det_params_t p;
    det_params_default(&p);
    det_sample_t s[32];
    det_baseline_t b;
    for (int i = 0; i < 32; i++) { /* hand moving during calibration */
        s[i].status = 0;
        s[i].distance_mm = (uint16_t)(i < 16 ? 500 : 150);
    }
    det_baseline_compute(&p, s, 32, &b);
    CHECK(b.kind == DET_KIND_UNSTABLE || b.kind == DET_KIND_BLOCKED);
    CHECK(b.threshold_mm < 150);

    fill(s, 32, 2, 0, 1); /* covered sensor: margin does not fit */
    det_baseline_compute(&p, s, 32, &b);
    CHECK(b.kind == DET_KIND_BLOCKED);
    CHECK(b.threshold_mm == 0);
    CHECK(!det_is_detection(&b, 0, 1));
}

static void test_outlier(void)
{
    det_params_t p;
    det_params_default(&p);
    det_sample_t s[32];
    det_baseline_t b;
    fill(s, 32, 300, 2, 1);
    s[7].distance_mm = 150; /* one outlier: 5 % quantile ignores it, d_min does not */
    det_baseline_compute(&p, s, 32, &b);
    CHECK(b.d_min_mm == 150);
    CHECK(b.d_low_mm >= 290);
}

static void test_series(void)
{
    det_ser_params_t p = {.interval_ms = 3000, .max_count = 3, .stale_ms = 60000, .stale_band_mm = 8};
    det_series_t s;
    memset(&s, 0, sizeof(s));
    int64_t t = 1000;
    det_series_start(&s, &p, t, 1, 200);
    CHECK(s.state == SER_ACTIVE && s.count == 1 && s.next_ms == t + 3000);

    /* moving animal: photos until max_count, then pause */
    t += 3000;
    CHECK(det_series_check(&s, &p, t, true, 1, 190) == SER_ACT_TRIGGER);
    t += 3000;
    CHECK(det_series_check(&s, &p, t, true, 1, 210) == SER_ACT_TRIGGER);
    CHECK(s.count == 3);
    t += 3000;
    CHECK(det_series_check(&s, &p, t, true, 1, 180) == SER_ACT_NONE);
    CHECK(s.state == SER_PAUSED);
    /* gone -> rearm */
    t += 3000;
    CHECK(det_series_check(&s, &p, t, false, 0, 0) == SER_ACT_REARM);
    CHECK(s.state == SER_IDLE);

    /* object that does not move -> new background after stale_ms */
    det_series_start(&s, &p, t, 2, 300);
    det_ser_action_t a = SER_ACT_NONE;
    int64_t start = t;
    while (t - start < 120000) {
        t += 3000;
        a = det_series_check(&s, &p, t, true, 2, (uint16_t)(300 + (t / 3000) % 3));
        if (a == SER_ACT_REBASELINE) break;
    }
    CHECK(a == SER_ACT_REBASELINE);
    CHECK(t - start >= 60000 && t - start <= 63000);

    /* moving object never becomes stale */
    det_series_start(&s, &p, t, 2, 300);
    start = t;
    a = SER_ACT_NONE;
    for (int k = 0; k < 40; k++) {
        t += 3000;
        a = det_series_check(&s, &p, t, true, 2, (uint16_t)(k % 2 ? 300 : 260));
        CHECK(a != SER_ACT_REBASELINE);
    }
}

static void test_config(void)
{
    app_config_t c;
    cfg_defaults(&c);
    CHECK(c.profile == PROFILE_ECO);
    CHECK(c.inter_measurement_ms == 100);
    CHECK(c.macro_period == 150);
    CHECK(c.k_sigma_x10 == 20);

    const cfg_desc_t *d = cfg_find("profile");
    CHECK(d != NULL);
    CHECK(cfg_set(&c, cfg_find("macro_period"), 80));
    CHECK(c.profile == PROFILE_CUSTOM);
    CHECK(cfg_set(&c, d, PROFILE_FAST));
    CHECK(c.inter_measurement_ms == 20);
    CHECK(c.macro_period == 150); /* profile restores the default macro period */
    CHECK(cfg_set(&c, d, PROFILE_BALANCED));
    CHECK(c.inter_measurement_ms == 50);
    CHECK(cfg_set(&c, d, PROFILE_MAX));
    CHECK(c.inter_measurement_ms == 12 && c.macro_period == 50);
    CHECK(cfg_set(&c, d, PROFILE_BALANCED));
    CHECK(c.macro_period == 150);

    const cfg_desc_t *im = cfg_find("inter_measurement_ms");
    CHECK(cfg_set(&c, im, 200));
    CHECK(c.profile == PROFILE_CUSTOM);
    CHECK(!cfg_set(&c, im, 9));     /* below 10 ms */
    CHECK(!cfg_set(&c, im, 70000)); /* above 60000 ms */
    CHECK(c.inter_measurement_ms == 200);

    CHECK(cfg_find("nope") == NULL);
    CHECK(cfg_find_ble(0xA3) == im);

    /* table sanity: unique names, keys <= 15 chars, unique BLE ids, default in range, u16 for BLE */
    for (size_t i = 0; i < g_cfg_count; i++) {
        const cfg_desc_t *a = &g_cfg_desc[i];
        CHECK(strlen(a->key) <= 15);
        CHECK(a->def >= a->min && a->def <= a->max);
        CHECK(a->min >= 0 && a->max <= 0xFFFF);
        for (size_t j = i + 1; j < g_cfg_count; j++) {
            CHECK(strcmp(a->name, g_cfg_desc[j].name) != 0);
            CHECK(strcmp(a->key, g_cfg_desc[j].key) != 0);
            CHECK(a->ble_id != g_cfg_desc[j].ble_id);
        }
    }
}

static int count_firsts(const det_counter_t *c)
{
    int n = 0;
    for (int i = 0; i < DET_EV_SENSORS; i++) {
        n += (c->t[i].active && (c->t[i].flags & DET_EV_FLAG_FIRST)) ? 1 : 0;
    }
    return n;
}

static void test_count(void)
{
    det_ev_params_t p = {.gap_ms = 1000, .merge_ms = 300, .stale_ms = 60000, .stale_band_mm = 8};
    det_counter_t c;

    /* two small frogs under sensor 1 and 3 at the same time -> 2 animals */
    det_count_init(&c, 1);
    for (int64_t t = 0; t < 2000; t += 50) {
        det_count_hit(&c, &p, t, 0, 240, 260);
        det_count_hit(&c, &p, t, 2, 245, 260);
    }
    CHECK(c.t[0].group != c.t[2].group && count_firsts(&c) == 2);

    /* each sensor ends on its own: sensor 1 leaves, sensor 3 stays */
    for (int64_t t = 2000; t < 4000; t += 50) {
        det_count_hit(&c, &p, t, 2, 245, 260);
    }
    CHECK(det_count_due(&c, &p, 3000) == 0); /* sensor 1 clear since 1950 */
    det_count_done(&c, 0);
    CHECK(det_count_due(&c, &p, 3000) == -1);
    CHECK(c.t[2].active && det_count_active(&c));
    CHECK(det_count_due(&c, &p, 4950) == 2);
    det_count_done(&c, 2);
    CHECK(!det_count_active(&c));

    /* same sensor, second frog after the gap -> new event, new animal */
    det_count_init(&c, 1);
    det_count_hit(&c, &p, 0, 1, 240, 260);
    CHECK(det_count_due(&c, &p, 1000) == 1);
    det_count_done(&c, 1);
    det_count_hit(&c, &p, 1500, 1, 240, 260);
    CHECK(c.t[1].group == 2 && (c.t[1].flags & DET_EV_FLAG_FIRST));

    /* wide animal covering sensors 2 and 3 at once -> one animal */
    det_count_init(&c, 1);
    for (int64_t t = 0; t < 1000; t += 50) {
        det_count_hit(&c, &p, t, 1, 200, 260);
        det_count_hit(&c, &p, t + 10, 2, 205, 260);
    }
    CHECK(c.t[1].group == c.t[2].group && count_firsts(&c) == 1);
    CHECK(c.t[1].max_height_mm == 60 && c.t[2].min_dist_mm == 205);

    /* the same with merging switched off -> two */
    det_ev_params_t p0 = p;
    p0.merge_ms = 0;
    det_count_init(&c, 1);
    det_count_hit(&c, &p0, 0, 1, 200, 260);
    det_count_hit(&c, &p0, 10, 2, 205, 260);
    CHECK(c.t[1].group != c.t[2].group && count_firsts(&c) == 2);

    /* walking along the row 1 -> 4 with overlapping spots -> one animal */
    det_count_init(&c, 1);
    int firsts = 0;
    for (int s = 0; s < 4; s++) {
        for (int k = 0; k < 6; k++) {
            int64_t t = s * 200 + k * 50;
            det_count_hit(&c, &p, t, (uint8_t)s, 200, 260);
            if (k == 0 && (c.t[s].flags & DET_EV_FLAG_FIRST)) firsts++;
        }
    }
    CHECK(firsts == 1);
    CHECK(c.t[0].group == c.t[3].group);

    /* neighbour, but not at the same time (sensor 2 left 2 s ago) -> new animal */
    det_count_init(&c, 1);
    det_count_hit(&c, &p, 0, 1, 230, 260);
    det_count_hit(&c, &p, 500, 2, 230, 260); /* sensor 2 last hit 500 ms ago > merge_ms */
    CHECK(c.t[1].group != c.t[2].group);

    /* object that does not move -> stale after 60 s, reported once per window */
    det_count_init(&c, 1);
    int reports = 0;
    for (int64_t t = 0; t <= 130000; t += 100) {
        if (det_count_hit(&c, &p, t, 3, (uint16_t)(240 + (t / 100) % 3), 260)) {
            if (reports == 0) CHECK(t >= 60000 && t <= 60100);
            reports++;
        }
    }
    CHECK(reports == 2 && (c.t[3].flags & DET_EV_FLAG_STALE));

    /* moving object never stale */
    det_count_init(&c, 1);
    for (int64_t t = 0; t <= 130000; t += 100) {
        CHECK(!det_count_hit(&c, &p, t, 1, (uint16_t)((t / 100) % 2 ? 240 : 200), 260));
    }

    /* open sensor: height unknown */
    det_count_init(&c, 1);
    det_count_hit(&c, &p, 0, 0, 500, 0);
    CHECK(c.t[0].max_height_mm == 0);
}

static void test_event_time(void)
{
    uint32_t out = 0;
    /* no reference at all */
    CHECK(!ev_true_time(5, 100, NULL, 0, NULL, 0, &out));

    /* boot at idx 0 (clock from 0); time set at idx 10: device showed 1000, true 1700000000 */
    uint32_t boots[] = {0, 50};
    ev_sync_t syncs[] = {
        {10, 1000, 1700000000u},
        /* idx 20: one day later the device clock is 864 s fast (1 %) */
        {20, 1700000000u + 86400u + 864u, 1700000000u + 86400u},
        /* idx 60: after a power-on (boot at 50) the clock restarted, set at device 500 */
        {60, 500, 1800000000u},
    };
    /* before the first sync: offset only */
    CHECK(ev_true_time(5, 400, syncs, 3, boots, 2, &out) && out == 1700000000u - 600);
    /* between syncs: drift corrected linearly (half a day -> 432 s fast removed) */
    CHECK(ev_true_time(15, 1700000000u + 43200u + 432u, syncs, 3, boots, 2, &out));
    CHECK(out >= 1700000000u + 43200u - 1 && out <= 1700000000u + 43200u + 1);
    /* after the last sync of the boot period: as is */
    CHECK(ev_true_time(30, 1700100000u, syncs, 3, boots, 2, &out) && out == 1700100000u);
    /* new boot period: only its own sync counts */
    CHECK(ev_true_time(55, 200, syncs, 3, boots, 2, &out) && out == 1800000000u - 300);
    CHECK(ev_true_time(70, 1800000100u, syncs, 3, boots, 2, &out) && out == 1800000100u);
}

int main(void)
{
    test_count();
    test_event_time();
    test_ground_close();
    test_margin_grows_with_noise();
    test_open();
    test_edge();
    test_unstable_and_blocked();
    test_outlier();
    test_series();
    test_config();
    printf("%d checks, %d failed\n", s_run, s_fail);
    return s_fail ? 1 : 0;
}
