/* Serial console over the native USB (USB-Serial-JTAG). Type "help". */
#include "cmds.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "app.h"
#include "driver/usb_serial_jtag.h"
#include "esp_console.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "events.h"
#include "led.h"
#include "triglog.h"

static const char *TAG = "cmds";

static int run(app_cmd_id_t id, int32_t a0, int32_t a1)
{
    app_cmd_t c = {.id = id, .arg0 = a0, .arg1 = a1};
    esp_err_t err = app_command(&c, true);
    if (err != ESP_OK) {
        printf("error: %s\n", esp_err_to_name(err));
        return 1;
    }
    return 0;
}

static int32_t arg_int(int argc, char **argv, int idx, int32_t def)
{
    return argc > idx ? (int32_t)strtol(argv[idx], NULL, 0) : def;
}

/* ---------------------------------------------------------------- status */

static void print_latency(void);

static int cmd_status(int argc, char **argv)
{
    app_status_t st;
    app_config_t cfg;
    app_get_status(&st);
    app_get_config(&cfg);
    static const char *const profiles[] = {"eco", "balanced", "fast", "custom", "max"};
    static const char *const modes[] = {"photo", "count", "both"};
    printf("mode      %s, %s\n", st.service_mode ? "service (USB)" : "field", modes[st.mode % 3]);
    printf("state     %s\n", app_state_name(st.state));
    printf("profile   %s, interval %" PRId32 " ms, macro period %" PRId32 "\n",
           profiles[cfg.profile <= PROFILE_MAX ? cfg.profile : PROFILE_CUSTOM], cfg.inter_measurement_ms, cfg.macro_period);
    printf("temp      %.1f C (calibrated at %.1f C)\n", st.temp_c, st.temp_base_c);
    printf("photos    %" PRIu32 " triggers, %" PRIu32 " series photos, %" PRIu32 " rejected\n", st.accepted,
           st.series, st.rejected);
    print_latency();
    printf("counted   %" PRIu32 " sensor events, %" PRIu32 " animals", st.counted, st.animals);
    if (st.active_mask) {
        printf(" (in progress at sensors 0x%x)", st.active_mask);
    }
    printf("\n");
    printf("sensors:\n");
    for (int i = 0; i < BOARD_TOF_COUNT; i++) {
        const det_baseline_t *b = &st.base[i];
        if (!(st.present_mask & (1u << i))) {
            printf("  %d: missing\n", i + 1);
            continue;
        }
        printf("  %d: %-8s valid %3u%%  mean %4u mm  sd %u.%u  low %4u  margin %3u  threshold %4u mm\n", i + 1,
               det_kind_name(b->kind), b->valid_pct, b->mean_mm, b->sd_x10 / 10, b->sd_x10 % 10, b->d_low_mm,
               b->margin_mm, b->threshold_mm);
    }
    return 0;
}

/* ---------------------------------------------------------------- simple commands */

static int cmd_i2c_scan(int argc, char **argv)
{
    return run(APP_CMD_I2C_SCAN, 0, 0);
}

static int cmd_tof(int argc, char **argv)
{
    /* "q" as last argument: no line per sample, only the summary (exact timing) */
    bool quiet = argc > 1 && strcmp(argv[argc - 1], "q") == 0;
    int sensor = argc - quiet > 2 ? (int)arg_int(argc, argv, 2, 0) : 0;
    return run(APP_CMD_TOF_STREAM, arg_int(argc, argv, 1, 20), sensor | (quiet ? 0x100 : 0));
}

static int cmd_live(int argc, char **argv)
{
    return run(APP_CMD_LIVE, arg_int(argc, argv, 1, 600), 0);
}

/* Detection runs as usual; every decision is reported as an @ line (page tools/live, view "Gerät").
 * Any key but '.' stops; once a '.' came, 3 s without one stop too (page closed). */
static int cmd_watch(int argc, char **argv)
{
    int64_t max_ms = (int64_t)arg_int(argc, argv, 1, 0) * 1000;
    const char *why = "timeout";
    int64_t t0 = esp_timer_get_time() / 1000, last_keep = 0, last_beat = 0;
    app_watch_begin();
    for (;;) {
        uint8_t ch;
        int64_t now = esp_timer_get_time() / 1000;
        if (usb_serial_jtag_read_bytes(&ch, 1, pdMS_TO_TICKS(20)) > 0) {
            if (ch != '.') {
                why = "stopped";
                break;
            }
            last_keep = now;
        }
        if (last_keep && now - last_keep > 3000) {
            why = "no keepalive";
            break;
        }
        if (max_ms > 0 && now - t0 >= max_ms) {
            break;
        }
        if (now - last_beat >= 1000) {
            app_watch_beat();
            last_beat = now;
        }
    }
    app_watch_end();
    while (usb_serial_jtag_read_bytes(&(uint8_t){0}, 1, pdMS_TO_TICKS(30)) > 0) {
        /* drop keepalives still on the way, they would end up on the command line */
    }
    printf("@E,%s\n", why);
    return 0;
}

static int cmd_calibrate(int argc, char **argv)
{
    bool countdown = argc > 1 && (strcmp(argv[1], "-c") == 0 || strcmp(argv[1], "countdown") == 0);
    return run(APP_CMD_CALIBRATE, countdown, 0);
}

static int cmd_factory_cal(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "show") == 0) {
        return run(APP_CMD_FACTORY_CAL, 0, APP_FACTORY_SHOW);
    }
    if (argc > 1 && strcmp(argv[1], "clear") == 0) {
        return run(APP_CMD_FACTORY_CAL, 0, APP_FACTORY_CLEAR);
    }
    if (argc > 1 && strcmp(argv[1], "xtalk") == 0) {
        int32_t mm = arg_int(argc, argv, 2, 0);
        if (mm < 50) {
            printf("usage: factory_cal xtalk <mm>  (flat target farther away, e.g. 300..600 mm)\n");
            return 1;
        }
        printf("Crosstalk calibration: flat target at %" PRId32 " mm in front of ALL sensors ...\n", mm);
        return run(APP_CMD_FACTORY_CAL, mm, APP_FACTORY_XTALK);
    }
    int32_t mm = arg_int(argc, argv, 1, 100);
    printf("Offset calibration: white/grey target at %" PRId32 " mm in front of ALL sensors ...\n", mm);
    return run(APP_CMD_FACTORY_CAL, mm, APP_FACTORY_OFFSET);
}

static int cmd_walktest(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "stop") == 0) {
        return run(APP_CMD_WALKTEST, -1, 0);
    }
    printf("Walk test: LED on while a sensor sees something (1 red, 2 green, 3 blue, 4 yellow, several white).\n"
           "Every single measurement below the threshold counts, no confirmation. 'walktest stop' ends it.\n");
    return run(APP_CMD_WALKTEST, arg_int(argc, argv, 1, 0), 0);
}

static int cmd_trigger(int argc, char **argv)
{
    return run(APP_CMD_TRIGGER, 0, 0);
}

static int cmd_sleep(int argc, char **argv)
{
    printf("Field mode until the BOOT button is held for 3 s.\n");
    return run(APP_CMD_SLEEP, 0, 0);
}

static int cmd_reboot(int argc, char **argv)
{
    return run(APP_CMD_RESET, 0, 0);
}

static int cmd_led(int argc, char **argv)
{
    if (argc < 2) {
        printf("usage: led <off|red|green|blue|yellow|cyan|magenta|white> [ms]\n");
        return 1;
    }
    led_color_t c = led_color_from_name(argv[1]);
    if (c >= LED_COLOR_COUNT) {
        printf("unknown color\n");
        return 1;
    }
    return run(APP_CMD_LED, c, arg_int(argc, argv, 2, 1000));
}

/* ---------------------------------------------------------------- config */

static void print_cfg(const app_config_t *c, const cfg_desc_t *d)
{
    printf("  %-22s = %-6" PRId32 " [%" PRId32 "..%" PRId32 ", default %" PRId32 "%s] %s\n", d->name, cfg_get(c, d),
           d->min, d->max, d->def, d->sensor_param ? ", recalibrates" : "", d->help);
}

static int cmd_config(int argc, char **argv)
{
    app_config_t c;
    app_get_config(&c);
    if (argc < 2 || strcmp(argv[1], "get") == 0) {
        if (argc >= 3) {
            const cfg_desc_t *d = cfg_find(argv[2]);
            if (!d) {
                printf("unknown parameter\n");
                return 1;
            }
            print_cfg(&c, d);
            return 0;
        }
        for (size_t i = 0; i < g_cfg_count; i++) {
            print_cfg(&c, &g_cfg_desc[i]);
        }
        return 0;
    }
    if (strcmp(argv[1], "set") == 0 && argc == 4) {
        app_cmd_t cmd = {.id = APP_CMD_CONFIG_SET, .arg0 = (int32_t)strtol(argv[3], NULL, 0)};
        strncpy(cmd.name, argv[2], sizeof(cmd.name) - 1);
        esp_err_t err = app_command(&cmd, true);
        if (err == ESP_ERR_NOT_FOUND) {
            printf("unknown parameter\n");
        } else if (err == ESP_ERR_INVALID_ARG) {
            printf("value out of range\n");
        } else if (err != ESP_OK) {
            printf("error: %s\n", esp_err_to_name(err));
        }
        return err == ESP_OK ? 0 : 1;
    }
    if (strcmp(argv[1], "reset") == 0) {
        return run(APP_CMD_CONFIG_RESET, 0, 0);
    }
    printf("usage: config [get [name]] | set <name> <value> | reset\n");
    return 1;
}

static int cmd_mode(int argc, char **argv)
{
    static const char *const names[] = {"photo", "count", "both"};
    if (argc >= 2) {
        int m = -1;
        for (int i = 0; i < 3; i++) {
            if (strcmp(argv[1], names[i]) == 0) {
                m = i;
            }
        }
        if (m < 0) {
            printf("usage: mode [photo|count|both]\n");
            return 1;
        }
        app_cmd_t cmd = {.id = APP_CMD_CONFIG_SET, .arg0 = m};
        strncpy(cmd.name, "mode", sizeof(cmd.name) - 1);
        esp_err_t err = app_command(&cmd, true);
        if (err != ESP_OK) {
            printf("error: %s\n", esp_err_to_name(err));
            return 1;
        }
    }
    app_config_t c;
    app_get_config(&c);
    printf("mode %s\n", names[c.mode % 3]);
    return 0;
}

/* ---------------------------------------------------------------- log */

/* Latency of the photos in the log: first sample below the threshold -> shutter signal. */
typedef struct {
    uint32_t n, sum, min, max, last;
} lat_stats_t;

static lat_stats_t latency_stats(void)
{
    lat_stats_t s = {.min = UINT32_MAX};
    size_t n = triglog_count();
    for (size_t i = 0; i < n; i++) {
        triglog_entry_t e;
        if (triglog_get(i, &e) && e.kind == LOG_ACCEPTED && e.reason > 0) {
            s.n++;
            s.sum += e.reason;
            s.last = e.reason;
            s.min = e.reason < s.min ? e.reason : s.min;
            s.max = e.reason > s.max ? e.reason : s.max;
        }
    }
    return s;
}

static void print_latency(void)
{
    lat_stats_t s = latency_stats();
    if (s.n == 0) {
        printf("latency   no photo measured yet (first sample -> shutter)\n");
        return;
    }
    printf("latency   last %" PRIu32 " ms, mean %" PRIu32 ", min %" PRIu32 ", max %" PRIu32
           " ms over %" PRIu32 " photos (first sample -> shutter%s)\n",
           s.last, (s.sum + s.n / 2) / s.n, s.min, s.max, s.n, s.max >= 255 ? ", 255 = longer" : "");
}

static int cmd_log(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "clear") == 0) {
        triglog_clear();
        return 0;
    }
    size_t n = triglog_count();
    size_t show = (size_t)arg_int(argc, argv, 2, 50);
    size_t first = n > show ? n - show : 0;
    printf("totals: accepted %" PRIu32 ", series %" PRIu32 ", rejected %" PRIu32 ", walktest %" PRIu32 "\n",
           triglog_total(LOG_ACCEPTED), triglog_total(LOG_SERIES), triglog_total(LOG_REJECTED),
           triglog_total(LOG_WALKTEST));
    print_latency();
    printf("   time_s  event       sensor  dist  thresh  status  reason / latency\n");
    for (size_t i = first; i < n; i++) {
        triglog_entry_t e;
        if (!triglog_get(i, &e)) {
            continue;
        }
        char sensor[4] = "-";
        if (e.sensor < BOARD_TOF_COUNT) {
            snprintf(sensor, sizeof(sensor), "%u", e.sensor + 1);
        }
        char why[16];
        if (e.kind == LOG_ACCEPTED) {
            snprintf(why, sizeof(why), e.reason ? "%u ms" : "-", e.reason);
        } else {
            snprintf(why, sizeof(why), "%s", triglog_reason_name(e.reason));
        }
        printf(" %8" PRIu32 "  %-10s  %-6s  %4u  %6u  %6u  %s\n", e.t_s, triglog_kind_name(e.kind), sensor,
               e.distance_mm, e.threshold_mm, e.status, why);
    }
    return 0;
}

/* ---------------------------------------------------------------- time */

static void fmt_utc(uint32_t t, char *buf, size_t len)
{
    time_t tt = (time_t)t;
    struct tm tm;
    gmtime_r(&tt, &tm);
    strftime(buf, len, "%Y-%m-%dT%H:%M:%SZ", &tm);
}

static int cmd_time(int argc, char **argv)
{
    if (argc == 3 && strcmp(argv[1], "set") == 0) {
        uint32_t t = (uint32_t)strtoul(argv[2], NULL, 10);
        if (t < 1600000000u) {
            printf("usage: time set <unix seconds UTC>\n"
                   "  PowerShell: [DateTimeOffset]::UtcNow.ToUnixTimeSeconds()   bash: date +%%s\n");
            return 1;
        }
        if (run(APP_CMD_TIME_SET, (int32_t)t, 0) != 0) {
            return 1;
        }
    }
    struct timeval tv;
    gettimeofday(&tv, NULL);
    char buf[32];
    fmt_utc((uint32_t)tv.tv_sec, buf, sizeof(buf));
    printf("%s (%lld)%s\n", buf, (long long)tv.tv_sec, tv.tv_sec < 1600000000 ? "  -> not set, use: time set <unix seconds>" : "");
    return 0;
}

/* ---------------------------------------------------------------- counting events */

#define MAX_REFS 256
static ev_sync_t s_syncs[MAX_REFS];
static uint32_t s_boots[MAX_REFS];

static void device_id(char *buf, size_t len)
{
    uint8_t m[6] = {0};
    esp_efuse_mac_get_default(m);
    snprintf(buf, len, "%02x:%02x:%02x:%02x:%02x:%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
}

/* Animal of record i = record number of its FIRST record (the nearest FIRST record with
 * the same group id; records are stored when an event ends, so it may come later). */
static uint32_t animal_of(size_t i, size_t n, const ev_rec_t *r)
{
    if (r->flags & EV_FLAG_FIRST) {
        return events_nr(i);
    }
    for (size_t k = 1; k <= 64; k++) {
        ev_rec_t o;
        if (i >= k && events_get(i - k, &o) && o.type == EV_REC_EVENT && (o.flags & EV_FLAG_FIRST) &&
            o.group == r->group) {
            return events_nr(i - k);
        }
        if (i + k < n && events_get(i + k, &o) && o.type == EV_REC_EVENT && (o.flags & EV_FLAG_FIRST) &&
            o.group == r->group) {
            return events_nr(i + k);
        }
    }
    return 0; /* first record of the animal was overwritten */
}

typedef struct {
    uint32_t first, last, mark, lost, new_events, new_animals;
} ev_info_t;

static ev_info_t info(void)
{
    ev_info_t in = {.mark = events_mark()};
    size_t n = events_count();
    if (n == 0) {
        return in;
    }
    in.first = events_nr(0);
    in.last = events_nr(n - 1);
    /* records between the last export and the oldest stored one were overwritten */
    in.lost = in.first > in.mark + 1 ? in.first - in.mark - 1 : 0;
    for (size_t i = 0; i < n; i++) {
        ev_rec_t r;
        if (events_nr(i) > in.mark && events_get(i, &r) && r.type == EV_REC_EVENT) {
            in.new_events++;
            in.new_animals += (r.flags & EV_FLAG_FIRST) ? 1 : 0;
        }
    }
    return in;
}

static int events_csv(bool only_new)
{
    size_t n = events_count();
    size_t ns = 0, nb = 0;
    for (size_t i = 0; i < n; i++) { /* pass 1: time references (also before the exported range) */
        ev_rec_t r;
        if (!events_get(i, &r)) continue;
        if (r.type == EV_REC_SYNC) {
            if (ns == MAX_REFS) { memmove(s_syncs, s_syncs + 1, sizeof(s_syncs[0]) * (MAX_REFS - 1)); ns--; }
            s_syncs[ns++] = (ev_sync_t){.idx = (uint32_t)i, .dev_s = r.t_s, .true_s = r.v};
        } else if (r.type == EV_REC_BOOT) {
            if (nb == MAX_REFS) { memmove(s_boots, s_boots + 1, sizeof(s_boots[0]) * (MAX_REFS - 1)); nb--; }
            s_boots[nb++] = (uint32_t)i;
        }
    }
    uint32_t from = only_new ? events_mark() : 0;
    char dev[20];
    device_id(dev, sizeof(dev));
    printf("device,nr,animal,first,start_utc,device_s,sensor,duration_ms,min_dist_mm,height_mm,stale\n");
    for (size_t i = 0; i < n; i++) {
        ev_rec_t r;
        uint32_t nr = events_nr(i);
        if (nr <= from || !events_get(i, &r) || r.type != EV_REC_EVENT) continue;
        char ts[40] = "";
        uint32_t t;
        if (ev_true_time((uint32_t)i, r.t_s, s_syncs, ns, s_boots, nb, &t)) {
            char base[32];
            fmt_utc(t, base, sizeof(base));
            base[strlen(base) - 1] = 0; /* drop Z, add hundredths */
            snprintf(ts, sizeof(ts), "%s.%02uZ", base, r.start_cs);
        }
        printf("%s,%" PRIu32 ",%" PRIu32 ",%u,%s,%" PRIu32 ".%02u,%u,%" PRIu32 ",%u,%u,%u\n", dev, nr,
               animal_of(i, n, &r), (r.flags & EV_FLAG_FIRST) ? 1 : 0, ts, r.t_s, r.start_cs, r.sensor + 1, r.v,
               r.min_dist_mm, r.height_mm, (r.flags & DET_EV_FLAG_STALE) ? 1 : 0);
    }
    return 0;
}

static int cmd_events(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "csv") == 0) {
        return events_csv(argc >= 3 && strcmp(argv[2], "new") == 0);
    }
    if (argc >= 2 && strcmp(argv[1], "clear") == 0) {
        return run(APP_CMD_EVENTS_CLEAR, 0, 0);
    }
    if (argc >= 2 && strcmp(argv[1], "info") == 0) { /* one line for tools */
        ev_info_t in = info();
        char dev[20];
        device_id(dev, sizeof(dev));
        printf("events info: device=%s first=%" PRIu32 " last=%" PRIu32 " mark=%" PRIu32 " lost=%" PRIu32
               " new_events=%" PRIu32 " new_animals=%" PRIu32 "\n",
               dev, in.first, in.last, in.mark, in.lost, in.new_events, in.new_animals);
        return 0;
    }
    if (argc >= 2 && strcmp(argv[1], "mark") == 0) {
        if (argc >= 3) {
            uint32_t nr = (uint32_t)strtoul(argv[2], NULL, 10);
            size_t n = events_count();
            if (n == 0 || nr > events_nr(n - 1)) {
                printf("error: record %" PRIu32 " does not exist yet\n", nr);
                return 1;
            }
            if (events_set_mark(nr) != 0) {
                printf("error: cannot store the mark\n");
                return 1;
            }
        }
        printf("exported up to record %" PRIu32 "\n", events_mark());
        return 0;
    }
    size_t n = events_count();
    uint32_t syncs = 0, boots = 0;
    uint32_t per[BOARD_TOF_COUNT] = {0};
    for (size_t i = 0; i < n; i++) {
        ev_rec_t r;
        if (!events_get(i, &r)) continue;
        syncs += r.type == EV_REC_SYNC;
        boots += r.type == EV_REC_BOOT;
        if (r.type == EV_REC_EVENT && r.sensor < BOARD_TOF_COUNT) per[r.sensor]++;
    }
    ev_info_t in = info();
    printf("%" PRIu32 " animals, %" PRIu32 " sensor events stored (sensor 1-4: %" PRIu32 " / %" PRIu32 " / %" PRIu32
           " / %" PRIu32 ")\n",
           events_animals(), events_counted(), per[0], per[1], per[2], per[3]);
    printf("not exported yet: %" PRIu32 " animals, %" PRIu32 " sensor events", in.new_animals, in.new_events);
    if (in.lost) {
        printf(" - %" PRIu32 " records were overwritten before they were exported", in.lost);
    }
    printf("\n%u of %u records used, %" PRIu32 " time syncs, %" PRIu32 " power-ons\n", (unsigned)n,
           (unsigned)events_capacity(), syncs, boots);
    printf("events csv [new] = export all / not yet exported, events mark <nr> = exported up to nr,\n"
           "events clear = erase. Set the time before reading out: time set <unix seconds>\n");
    return 0;
}

/* ---------------------------------------------------------------- registration */

void cmds_start(void)
{
    esp_console_repl_t *repl = NULL;
    esp_console_repl_config_t rc = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    rc.prompt = "reptrap> ";
    rc.max_cmdline_length = 128;
    esp_console_dev_usb_serial_jtag_config_t hw = ESP_CONSOLE_DEV_USB_SERIAL_JTAG_CONFIG_DEFAULT();
    if (esp_console_new_repl_usb_serial_jtag(&hw, &rc, &repl) != ESP_OK) {
        ESP_LOGE(TAG, "console init failed");
        return;
    }
    esp_console_register_help_command();

    const esp_console_cmd_t cmds[] = {
        {.command = "status", .help = "mode, sensors, baselines, counters", .func = cmd_status},
        {.command = "i2c_scan", .help = "list I2C devices (expect 0x14 0x1e 0x28 0x32)", .func = cmd_i2c_scan},
        {.command = "tof", .help = "live measurements, then timing and noise", .hint = "[samples] [sensor 1-4] [q = summary only]", .func = cmd_tof},
        {.command = "live", .help = "data stream for the live page (tools/live), any key stops, no detection meanwhile",
         .hint = "[max seconds = 600]", .func = cmd_live},
        {.command = "watch", .help = "detection as usual, every decision as an @ line (tools/live, view Gerät), any key stops",
         .hint = "[max seconds = no limit]", .func = cmd_watch},
        {.command = "calibrate", .help = "new baseline for all sensors", .hint = "[-c = with countdown]",
         .func = cmd_calibrate},
        {.command = "factory_cal", .help = "offset (step 1, 100 mm) / cover glass crosstalk (step 2, farther target) calibration",
         .hint = "[mm=100] | xtalk <mm> | show | clear",
         .func = cmd_factory_cal},
        {.command = "walktest", .help = "live view: LED on while a sensor detects, no photo", .hint = "[seconds | stop]",
         .func = cmd_walktest},
        {.command = "trigger", .help = "take a photo", .func = cmd_trigger},
        {.command = "mode", .help = "show / set the operating mode", .hint = "[photo | count | both]",
         .func = cmd_mode},
        {.command = "config", .help = "show / change settings", .hint = "[get [name] | set <name> <value> | reset]",
         .func = cmd_config},
        {.command = "log", .help = "trigger log", .hint = "[show [n] | clear]", .func = cmd_log},
        {.command = "events", .help = "counting mode: stored events",
         .hint = "[csv [new] | info | mark [nr] | clear]", .func = cmd_events},
        {.command = "time", .help = "show / set the device clock (UTC)", .hint = "[set <unix seconds>]",
         .func = cmd_time},
        {.command = "led", .help = "test the LED", .hint = "<color> [ms]", .func = cmd_led},
        {.command = "sleep", .help = "field mode (light sleep) although USB is connected", .func = cmd_sleep},
        {.command = "reboot", .help = "restart with full setup", .func = cmd_reboot},
    };
    for (size_t i = 0; i < sizeof(cmds) / sizeof(cmds[0]); i++) {
        ESP_ERROR_CHECK(esp_console_cmd_register(&cmds[i]));
    }
    ESP_ERROR_CHECK(esp_console_start_repl(repl));
}
