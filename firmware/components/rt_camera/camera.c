#include "camera.h"

#include "board.h"

void camera_init(void)
{
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << BOARD_PIN_FOCUS) | (1ULL << BOARD_PIN_SHUTTER),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_set_level(BOARD_PIN_FOCUS, 0);
    gpio_set_level(BOARD_PIN_SHUTTER, 0);
    gpio_config(&io);
    gpio_set_level(BOARD_PIN_FOCUS, 0);
    gpio_set_level(BOARD_PIN_SHUTTER, 0);
}

void camera_focus(bool on)
{
    gpio_set_level(BOARD_PIN_FOCUS, on ? 1 : 0);
}

void camera_shutter(bool on)
{
    gpio_set_level(BOARD_PIN_SHUTTER, on ? 1 : 0);
}

void camera_release(void)
{
    gpio_set_level(BOARD_PIN_SHUTTER, 0);
    gpio_set_level(BOARD_PIN_FOCUS, 0);
}
