#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>

#include "bell_config.h"
#include "bell_holidays.h"
#include "bell_output.h"
#include "bell_profiles.h"
#include "bell_schedule.h"
#include "bell_storage.h"
#include "esp_idf_version.h"
#include "esp_log.h"
#include "esp_system.h"
#include "rtc_driver.h"
#include "sdkconfig.h"

#ifdef CONFIG_BT_BLUEDROID_ENABLED
#include "bell_ble.h"
#include "bell_security.h"
#endif

#ifdef CONFIG_SMARTBELL_SCHEDULER_BENCH
#include "bell_scheduler.h"
#endif

#ifdef CONFIG_SMARTBELL_BELL_OUTPUT_TEST
#include "bell_output_test.h"
#else
#include "uart_transport.h"
#endif

#ifdef CONFIG_BT_BLUEDROID_ENABLED
static void prepare_pin_restart(void)
{
#ifdef CONFIG_SMARTBELL_SCHEDULER_BENCH
    esp_err_t scheduler_error = bell_scheduler_stop();
    if (scheduler_error != ESP_OK) {
        ESP_LOGW("SMARTBELL", "Scheduler stop before restart failed: %s", esp_err_to_name(scheduler_error));
    }
#endif
    esp_err_t output_error = bell_output_stop();
    if (output_error != ESP_OK) {
        ESP_LOGW("SMARTBELL", "Bell output stop before restart failed: %s", esp_err_to_name(output_error));
    }
}
#endif

#ifdef CONFIG_SMARTBELL_SERIAL_APP_COMMANDS
static int discard_diagnostic_log(const char *format, va_list args)
{
    (void)format;
    (void)args;
    return 0;
}
#endif

static void report_rtc_at_startup(void)
{
    esp_err_t error = rtc_driver_init();
    if (error == ESP_ERR_NOT_FOUND) {
        ESP_LOGW("RTC", "DS3231 not detected at address 0x%02X", RTC_I2C_ADDRESS);
        return;
    }
    if (error != ESP_OK) {
        ESP_LOGW("RTC", "Initialization failed: %s", esp_err_to_name(error));
        return;
    }

    ESP_LOGI("RTC", "DS3231 detected at address 0x%02X", RTC_I2C_ADDRESS);
    ESP_LOGI("RTC", "Initialization successful");
    rtc_datetime_t time;
    error = rtc_driver_get_time(&time);
    if (error == ESP_OK) {
        ESP_LOGI("RTC", "Date: %04u-%02u-%02u", time.year, time.month, time.day);
        ESP_LOGI("RTC", "Time: %02u:%02u:%02u", time.hour, time.minute, time.second);
        ESP_LOGI("RTC", "Time valid");
    } else if (error == ESP_ERR_INVALID_RESPONSE) {
        ESP_LOGW("RTC", "Clock validity not confirmed");
    } else {
        ESP_LOGW("RTC", "I2C transaction failed: %s", esp_err_to_name(error));
    }
}

void app_main(void)
{
#ifdef CONFIG_SMARTBELL_SERIAL_APP_COMMANDS
    esp_log_set_vprintf(discard_diagnostic_log);
#else
    puts("[SMARTBELL] ESP-IDF firmware");
    puts("[SMARTBELL] Milestone M0");
    puts("[SMARTBELL] System initialized");
    printf("[SMARTBELL] ESP-IDF version: %s\n", esp_get_idf_version());
    printf("[SMARTBELL] Available heap: %" PRIu32 " bytes\n", esp_get_free_heap_size());
    puts("[SMARTBELL] Milestone M1");
    puts("[SMARTBELL] Milestone M2");
    puts("[SMARTBELL] Milestone M3");
    puts("[SMARTBELL] Milestone M4");
    puts("[SMARTBELL] Milestone M5");
    puts("[SMARTBELL] Milestone M6");
    puts("[SMARTBELL] Milestone M7");
    puts("[SMARTBELL] Milestone M8");
    puts("[SMARTBELL] Milestone M9");
    puts("[SMARTBELL] Milestone M10");
    puts("[SMARTBELL] Milestone M11");
#endif

    esp_err_t error = bell_output_init();
    if (error != ESP_OK) {
        ESP_LOGE("SMARTBELL", "Bell output initialization failed: %s", esp_err_to_name(error));
        return;
    }

    report_rtc_at_startup();

    if (bell_storage_init() == ESP_OK) {
        if (bell_profiles_load() == ESP_OK) {
            bell_schedule_load();
        }
        bell_holidays_load();
    }

#ifdef CONFIG_SMARTBELL_SCHEDULER_BENCH
    error = bell_scheduler_init();
    if (error == ESP_OK) {
        error = bell_scheduler_start();
    }
    if (error != ESP_OK) {
        ESP_LOGW("SMARTBELL", "Automatic scheduler unavailable: %s", esp_err_to_name(error));
    }
#else
    ESP_LOGI("SMARTBELL", "Automatic scheduler disabled in this build");
#endif

#ifdef CONFIG_BT_BLUEDROID_ENABLED
    error = bell_security_init();
    if (error == ESP_OK) {
        error = bell_ble_init();
    }
    esp_err_t monitor_error = bell_security_start_monitor(prepare_pin_restart);
    if (monitor_error != ESP_OK) {
        ESP_LOGE("SMARTBELL", "PIN recovery and restart monitor failed: %s", esp_err_to_name(monitor_error));
        if (error == ESP_OK) {
            error = monitor_error;
        }
    }
    if (error == ESP_OK) {
        error = bell_ble_start();
    }
    if (error != ESP_OK) {
        ESP_LOGW("SMARTBELL", "BLE unavailable: %s", esp_err_to_name(error));
    } else {
        ESP_LOGI("SMARTBELL", "Free heap after BLE setup: %" PRIu32 " bytes", esp_get_free_heap_size());
    }
#endif

#ifdef CONFIG_SMARTBELL_BELL_OUTPUT_TEST
    bell_output_test_run();
#else
    error = uart_transport_run();
    if (error != ESP_OK) {
        ESP_LOGE("SMARTBELL", "UART JSON transport failed: %s", esp_err_to_name(error));
    }
#endif
}
