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

    const cfg_desc_t *d = cfg_find("profile");
    CHECK(d != NULL);
    CHECK(cfg_set(&c, d, PROFILE_FAST));
    CHECK(c.inter_measurement_ms == 20);
    CHECK(cfg_set(&c, d, PROFILE_BALANCED));
    CHECK(c.inter_measurement_ms == 50);

    const cfg_desc_t *im = cfg_find("inter_measurement_ms");
    CHECK(cfg_set(&c, im, 200));
    CHECK(c.profile == PROFILE_CUSTOM);
    CHECK(!cfg_set(&c, im, 10));    /* below 20 ms */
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

int main(void)
{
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
