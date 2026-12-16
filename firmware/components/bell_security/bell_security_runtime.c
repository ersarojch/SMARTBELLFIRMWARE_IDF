#include <stdio.h>

#include "bell_security.h"

#include "bell_config.h"
#include "bell_security_runtime.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

enum {
    POLL_MS = 20,
    MONITOR_STACK_BYTES = 3584,
    MONITOR_PRIORITY = 3,
};

static const char *const TAG = "SECURITY";
static StaticTask_t monitor_task;
static StackType_t monitor_stack[MONITOR_STACK_BYTES / sizeof(StackType_t)];
static TaskHandle_t monitor_handle;
static bool button_available;
static void (*prepare_restart)(void);

static void poll_recovery_button(bell_security_button_t *button, int64_t now_ms)
{
    bool was_pressed = button->debounced_pressed;
    bool pressed = gpio_get_level(BELL_SECURITY_RESET_GPIO) == BELL_SECURITY_RESET_ACTIVE_LEVEL;
    bool recover = bell_security_sample_button(button, pressed, now_ms);
    if (button->debounced_pressed != was_pressed) {
        const char *state = button->debounced_pressed ? "pressed" : "released";
#ifdef CONFIG_SMARTBELL_SERIAL_APP_COMMANDS
        printf("[SECURITY] PIN recovery button %s\n", state);
        fflush(stdout);
#else
        ESP_LOGI(TAG, "PIN recovery button %s", state);
#endif
    }
    if (recover) {
        esp_err_t error = bell_security_stage_recovery(now_ms);
        if (error != ESP_OK) {
            ESP_LOGW(TAG, "PIN recovery could not be staged: %s", esp_err_to_name(error));
        }
    }
}

static void monitor(void *arg)
{
    (void)arg;
    bell_security_button_t button = {
        .level_since_ms = esp_timer_get_time() / 1000,
        .pressed = button_available && gpio_get_level(BELL_SECURITY_RESET_GPIO) == BELL_SECURITY_RESET_ACTIVE_LEVEL,
    };
    TickType_t sample_tick = xTaskGetTickCount();
    for (;;) {
        int64_t now_ms = esp_timer_get_time() / 1000;
        if (button_available) {
            poll_recovery_button(&button, now_ms);
        }
        if (bell_security_restart_due(now_ms)) {
            if (prepare_restart != NULL) {
                prepare_restart();
            }
            ESP_LOGI(TAG, "Restarting to apply staged PIN and revoke bonds");
            esp_restart();
        }
        vTaskDelayUntil(&sample_tick, pdMS_TO_TICKS(POLL_MS));
    }
}

esp_err_t bell_security_start_monitor(void (*before_restart)(void))
{
    if (monitor_handle != NULL) {
        return ESP_OK;
    }

    const gpio_config_t config = {
        .pin_bit_mask = 1ULL << BELL_SECURITY_RESET_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = BELL_SECURITY_RESET_ACTIVE_LEVEL == 0 ? GPIO_PULLUP_ENABLE : GPIO_PULLUP_DISABLE,
        .pull_down_en = BELL_SECURITY_RESET_ACTIVE_LEVEL == 1 ? GPIO_PULLDOWN_ENABLE : GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    esp_err_t error = gpio_config(&config);
    button_available = error == ESP_OK;
    if (button_available) {
        ESP_LOGI(TAG, "PIN recovery button ready on GPIO%d (%s = pressed)", BELL_SECURITY_RESET_GPIO,
                 BELL_SECURITY_RESET_ACTIVE_LEVEL == 1 ? "HIGH" : "LOW");
    } else {
        ESP_LOGE(TAG, "PIN recovery button unavailable: %s", esp_err_to_name(error));
    }
    prepare_restart = before_restart;
    monitor_handle = xTaskCreateStatic(monitor, "bell_security", MONITOR_STACK_BYTES, NULL, MONITOR_PRIORITY,
                                       monitor_stack, &monitor_task);
    return monitor_handle != NULL ? ESP_OK : ESP_ERR_NO_MEM;
}
