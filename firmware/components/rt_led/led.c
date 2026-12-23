#include "led.h"

#include <string.h>
#include "board.h"
#include "driver/ledc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define LED_MODE LEDC_LOW_SPEED_MODE
#define LED_TIMER LEDC_TIMER_0
#define LED_RES LEDC_TIMER_10_BIT
#define LED_MAX 1023

static const gpio_num_t k_pins[3] = {BOARD_PIN_LED_R, BOARD_PIN_LED_G, BOARD_PIN_LED_B};
static const ledc_channel_t k_ch[3] = {LEDC_CHANNEL_0, LEDC_CHANNEL_1, LEDC_CHANNEL_2};

static const uint8_t k_colors[LED_COLOR_COUNT][3] = {
    [LED_OFF] = {0, 0, 0},         [LED_RED] = {255, 0, 0},      [LED_GREEN] = {0, 255, 0},
    [LED_BLUE] = {0, 0, 255},      [LED_YELLOW] = {255, 160, 0}, [LED_CYAN] = {0, 255, 255},
    [LED_MAGENTA] = {255, 0, 255}, [LED_WHITE] = {255, 255, 255},
};
static const char *k_names[LED_COLOR_COUNT] = {"off", "red", "green", "blue", "yellow", "cyan", "magenta", "white"};

void led_init(void)
{
    ledc_timer_config_t t = {
        .speed_mode = LED_MODE,
        .duty_resolution = LED_RES,
        .timer_num = LED_TIMER,
        .freq_hz = 2000,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ledc_timer_config(&t);
    for (int i = 0; i < 3; i++) {
        ledc_channel_config_t c = {
            .gpio_num = k_pins[i],
            .speed_mode = LED_MODE,
            .channel = k_ch[i],
            .timer_sel = LED_TIMER,
            .duty = LED_MAX, /* active low: full duty = off */
            .hpoint = 0,
        };
        ledc_channel_config(&c);
    }
    led_rgb(0, 0, 0);
}

void led_rgb(uint8_t r, uint8_t g, uint8_t b)
{
    const uint8_t v[3] = {r, g, b};
    for (int i = 0; i < 3; i++) {
        if (v[i] == 0) {
            /* stop PWM, pin static high = LED off (also during light sleep) */
            ledc_stop(LED_MODE, k_ch[i], 1);
        } else {
            ledc_set_duty(LED_MODE, k_ch[i], LED_MAX - ((uint32_t)v[i] * LED_MAX) / 255);
            ledc_update_duty(LED_MODE, k_ch[i]);
        }
    }
}

void led_set(led_color_t c)
{
    if (c >= LED_COLOR_COUNT) {
        c = LED_OFF;
    }
    led_rgb(k_colors[c][0], k_colors[c][1], k_colors[c][2]);
}

void led_blink(led_color_t c, int n, int on_ms, int off_ms)
{
    for (int i = 0; i < n; i++) {
        led_set(c);
        vTaskDelay(pdMS_TO_TICKS(on_ms));
        led_set(LED_OFF);
        if (off_ms > 0) {
            vTaskDelay(pdMS_TO_TICKS(off_ms));
        }
    }
}

const char *led_color_name(led_color_t c)
{
    return c < LED_COLOR_COUNT ? k_names[c] : "?";
}

led_color_t led_color_from_name(const char *name)
{
    for (int i = 0; i < LED_COLOR_COUNT; i++) {
        if (strcmp(name, k_names[i]) == 0) {
            return (led_color_t)i;
        }
    }
    return LED_COLOR_COUNT;
}
