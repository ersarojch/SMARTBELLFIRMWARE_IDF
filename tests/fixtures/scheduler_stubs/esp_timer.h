#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

typedef struct mock_esp_timer *esp_timer_handle_t;
enum { ESP_TIMER_TASK };

typedef struct {
    void (*callback)(void *);
    void *arg;
    int dispatch_method;
    const char *name;
} esp_timer_create_args_t;

int64_t esp_timer_get_time(void);
esp_err_t esp_timer_create(const esp_timer_create_args_t *args, esp_timer_handle_t *handle);
esp_err_t esp_timer_start_once(esp_timer_handle_t handle, uint64_t timeout_us);
esp_err_t esp_timer_stop(esp_timer_handle_t handle);
bool esp_timer_is_active(esp_timer_handle_t handle);
