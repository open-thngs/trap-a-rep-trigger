#include "power.h"

#include "board.h"
#include "driver/temperature_sensor.h"
#include "esp_log.h"

static temperature_sensor_handle_t s_temp;
static const char *TAG = "power";

void power_init(void)
{
    gpio_config_t vbus = {
        .pin_bit_mask = 1ULL << BOARD_PIN_VBUS,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE, /* external 10k to GND */
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&vbus);
    gpio_config_t btn = {
        .pin_bit_mask = 1ULL << BOARD_PIN_BUTTON,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&btn);

    temperature_sensor_config_t tc = TEMPERATURE_SENSOR_CONFIG_DEFAULT(-10, 80);
    if (temperature_sensor_install(&tc, &s_temp) != ESP_OK) {
        ESP_LOGW(TAG, "temperature sensor not available");
        s_temp = NULL;
    }
}

bool power_vbus(void)
{
    return gpio_get_level(BOARD_PIN_VBUS) == 1;
}

bool power_button(void)
{
    return gpio_get_level(BOARD_PIN_BUTTON) == 0;
}

float power_chip_temp(void)
{
    float t = 0;
    if (s_temp && temperature_sensor_enable(s_temp) == ESP_OK) {
        temperature_sensor_get_celsius(s_temp, &t);
        temperature_sensor_disable(s_temp);
    }
    return t;
}

esp_sleep_wakeup_cause_t power_light_sleep(const power_wake_t *w)
{
    for (int pin = 0; pin < 64; pin++) {
        if (w->gpio_low_mask & (1ULL << pin)) {
            gpio_wakeup_enable((gpio_num_t)pin, GPIO_INTR_LOW_LEVEL);
        }
    }
    if (w->button) {
        gpio_wakeup_enable(BOARD_PIN_BUTTON, GPIO_INTR_LOW_LEVEL);
    }
    if (w->vbus) {
        gpio_wakeup_enable(BOARD_PIN_VBUS, GPIO_INTR_HIGH_LEVEL);
    }
    esp_sleep_enable_gpio_wakeup();
    if (w->timer_us > 0) {
        esp_sleep_enable_timer_wakeup((uint64_t)w->timer_us);
    }

    esp_light_sleep_start();
    esp_sleep_wakeup_cause_t cause = esp_sleep_get_wakeup_cause();

    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
    for (int pin = 0; pin < 64; pin++) {
        if (w->gpio_low_mask & (1ULL << pin)) {
            gpio_wakeup_disable((gpio_num_t)pin);
        }
    }
    if (w->button) {
        gpio_wakeup_disable(BOARD_PIN_BUTTON);
    }
    if (w->vbus) {
        gpio_wakeup_disable(BOARD_PIN_VBUS);
    }
    return cause;
}
