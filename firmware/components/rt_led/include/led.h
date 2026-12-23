/* RGB status LED (common anode, active low) driven by LEDC PWM. */
#pragma once

#include <stdint.h>

typedef enum {
    LED_OFF = 0,
    LED_RED,
    LED_GREEN,
    LED_BLUE,
    LED_YELLOW,
    LED_CYAN,
    LED_MAGENTA,
    LED_WHITE,
    LED_COLOR_COUNT
} led_color_t;

void led_init(void);
void led_rgb(uint8_t r, uint8_t g, uint8_t b);
void led_set(led_color_t c);
/* Blocking blink: n times on_ms on / off_ms off, LED off afterwards. */
void led_blink(led_color_t c, int n, int on_ms, int off_ms);
const char *led_color_name(led_color_t c);
led_color_t led_color_from_name(const char *name);
