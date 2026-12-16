#pragma once

#include "esp_err.h"
#include "esp_log.h"

#define ESP_RETURN_ON_ERROR(expression, tag, ...) do { \
    esp_err_t check_result = (expression);            \
    if (check_result != ESP_OK) {                      \
        ESP_LOGE(tag, __VA_ARGS__);                    \
        return check_result;                          \
    }                                                  \
} while (0)
