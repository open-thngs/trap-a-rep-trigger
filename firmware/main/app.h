#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "board.h"
#include "config.h"
#include "detector.h"
#include "esp_err.h"

typedef enum {
    APP_CMD_TRIGGER = 1,
    APP_CMD_CALIBRATE,  /* arg0: 1 = with countdown */
    APP_CMD_WALKTEST,   /* arg0: seconds (0 = config) */
    APP_CMD_FACTORY_CAL,/* arg0: target distance mm, arg1: app_factory_op_t */
    APP_CMD_TOF_STREAM, /* arg0: number of samples per sensor */
    APP_CMD_CONFIG_SET, /* name, arg0 = value */
    APP_CMD_CONFIG_RESET,
    APP_CMD_BLE_STOP,
    APP_CMD_RESET,
    APP_CMD_SLEEP,      /* field mode even with USB connected (power measurement) */
    APP_CMD_LED,        /* arg0 color, arg1 ms */
    APP_CMD_I2C_SCAN,
    APP_CMD_TIME_SET,     /* arg0: unix time (UTC) */
    APP_CMD_EVENTS_CLEAR, /* erase the counting event store */
    APP_CMD_LIVE,         /* arg0: max seconds; stream for the live page until a key */
} app_cmd_id_t;

typedef enum {
    APP_FACTORY_OFFSET = 0, /* step 1, target ~100 mm */
    APP_FACTORY_XTALK,      /* step 2, target farther away */
    APP_FACTORY_SHOW,
    APP_FACTORY_CLEAR,
} app_factory_op_t;

typedef struct {
    app_cmd_id_t id;
    int32_t arg0;
    int32_t arg1;
    char name[32];
} app_cmd_t;

typedef enum {
    APP_STATE_READY = 0,
    APP_STATE_CALIBRATING,
    APP_STATE_SERIES,
    APP_STATE_WALKTEST,
} app_state_t;

typedef struct {
    app_state_t state;
    bool service_mode;
    uint8_t present_mask;
    det_baseline_t base[BOARD_TOF_COUNT];
    float temp_c;
    float temp_base_c;
    uint32_t accepted, rejected, series;
    uint8_t mode;       /* cfg_mode_t */
    uint8_t active_mask; /* counting: sensors with an event in progress */
    uint32_t counted;    /* counting: sensor events stored */
    uint32_t animals;    /* counting: animals (neighbour events merged) */
} app_status_t;

void app_run(void);
/* Queue a command for the main task. wait=true blocks until it is done (console). */
esp_err_t app_command(const app_cmd_t *cmd, bool wait);
void app_get_status(app_status_t *out);
void app_get_config(app_config_t *out);
const char *app_state_name(app_state_t s);
/* "watch": detection keeps running and reports every decision as an @ line (console task) */
void app_watch_begin(void); /* prints @W, @I, @C, @B */
void app_watch_end(void);
void app_watch_beat(void); /* prints @H: time, state, counting sensors */
