#pragma once

#include <stdint.h>
#include "esp_err.h"

enum {
    GPIO_MODE_INPUT, GPIO_MODE_OUTPUT,
    GPIO_PULLUP_DISABLE, GPIO_PULLUP_ENABLE, GPIO_PULLDOWN_DISABLE, GPIO_PULLDOWN_ENABLE, GPIO_INTR_DISABLE,
};

typedef struct {
    uint64_t pin_bit_mask;
    int mode, pull_up_en, pull_down_en, intr_type;
} gpio_config_t;

esp_err_t gpio_config(const gpio_config_t *config);
esp_err_t gpio_set_level(int gpio, uint32_t level);
int gpio_get_level(int gpio);
