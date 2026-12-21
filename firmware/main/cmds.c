/* Serial console over the native USB (USB-Serial-JTAG). Type "help". */
#include "cmds.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "esp_console.h"
#include "esp_log.h"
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

static int cmd_status(int argc, char **argv)
{
    app_status_t st;
    app_config_t cfg;
    app_get_status(&st);
    app_get_config(&cfg);
    static const char *const profiles[] = {"eco", "balanced", "fast", "custom"};
    printf("mode      %s\n", st.service_mode ? "service (USB)" : "field");
    printf("state     %s\n", app_state_name(st.state));
    printf("profile   %s, interval %" PRId32 " ms, macro period %" PRId32 "\n",
           profiles[cfg.profile & 3], cfg.inter_measurement_ms, cfg.macro_period);
    printf("temp      %.1f C (calibrated at %.1f C)\n", st.temp_c, st.temp_base_c);
    printf("photos    %" PRIu32 " triggers, %" PRIu32 " series photos, %" PRIu32 " rejected\n", st.accepted,
           st.series, st.rejected);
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
    return run(APP_CMD_TOF_STREAM, arg_int(argc, argv, 1, 20), arg_int(argc, argv, 2, 0));
}

static int cmd_calibrate(int argc, char **argv)
{
    bool countdown = argc > 1 && (strcmp(argv[1], "-c") == 0 || strcmp(argv[1], "countdown") == 0);
    return run(APP_CMD_CALIBRATE, countdown, 0);
}

static int cmd_factory_cal(int argc, char **argv)
{
    int32_t mm = arg_int(argc, argv, 1, 100);
    printf("Factory calibration: white/grey target at %" PRId32 " mm in front of ALL sensors ...\n", mm);
    return run(APP_CMD_FACTORY_CAL, mm, 0);
}

static int cmd_walktest(int argc, char **argv)
{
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

/* ---------------------------------------------------------------- log */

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
    printf("   time_s  event       sensor  dist  thresh  status  reason\n");
    for (size_t i = first; i < n; i++) {
        triglog_entry_t e;
        if (!triglog_get(i, &e)) {
            continue;
        }
        char sensor[4] = "-";
        if (e.sensor < BOARD_TOF_COUNT) {
            snprintf(sensor, sizeof(sensor), "%u", e.sensor + 1);
        }
        printf(" %8" PRIu32 "  %-10s  %-6s  %4u  %6u  %6u  %s\n", e.t_s, triglog_kind_name(e.kind), sensor,
               e.distance_mm, e.threshold_mm, e.status, triglog_reason_name(e.reason));
    }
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
        {.command = "tof", .help = "live measurements", .hint = "[samples] [sensor 1-4]", .func = cmd_tof},
        {.command = "calibrate", .help = "new baseline for all sensors", .hint = "[-c = with countdown]",
         .func = cmd_calibrate},
        {.command = "factory_cal", .help = "offset/crosstalk calibration against a target", .hint = "[mm=100]",
         .func = cmd_factory_cal},
        {.command = "walktest", .help = "blink blue on detection, no photo", .hint = "[seconds]",
         .func = cmd_walktest},
        {.command = "trigger", .help = "take a photo", .func = cmd_trigger},
        {.command = "config", .help = "show / change settings", .hint = "[get [name] | set <name> <value> | reset]",
         .func = cmd_config},
        {.command = "log", .help = "trigger log", .hint = "[show [n] | clear]", .func = cmd_log},
        {.command = "led", .help = "test the LED", .hint = "<color> [ms]", .func = cmd_led},
        {.command = "sleep", .help = "field mode (light sleep) although USB is connected", .func = cmd_sleep},
        {.command = "reboot", .help = "restart with full setup", .func = cmd_reboot},
    };
    for (size_t i = 0; i < sizeof(cmds) / sizeof(cmds[0]); i++) {
        ESP_ERROR_CHECK(esp_console_cmd_register(&cmds[i]));
    }
    ESP_ERROR_CHECK(esp_console_start_repl(repl));
}
