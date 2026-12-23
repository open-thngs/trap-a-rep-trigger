/* VBUS detection, BOOT button, chip temperature and light sleep. */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_sleep.h"

typedef struct {
    uint64_t gpio_low_mask; /* wake when any of these GPIOs is low */
    bool button;            /* wake on BOOT button press */
    bool vbus;              /* wake when USB is plugged in */
    int64_t timer_us;       /* 0 = no timer */
} power_wake_t;

void power_init(void);
bool power_vbus(void);
bool power_button(void);
float power_chip_temp(void);
/* Light sleep: RAM, GPIO states and peripherals are kept, wake-up < 1 ms. */
esp_sleep_wakeup_cause_t power_light_sleep(const power_wake_t *w);
