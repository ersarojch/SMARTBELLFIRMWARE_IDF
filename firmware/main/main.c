#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>

#include "bell_config.h"
#include "bell_holidays.h"
#include "bell_identity.h"
#include "bell_output.h"
#include "bell_profile_scheduler.h"
#include "bell_profiles.h"
#include "bell_schedule.h"
#include "bell_storage.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_system.h"
#include "rtc_driver.h"
#include "sdkconfig.h"

#ifdef CONFIG_BT_BLUEDROID_ENABLED
#include "bell_ble.h"
#include "bell_security.h"
#endif

#ifdef CONFIG_SMARTBELL_SCHEDULER_ENABLED
#include "bell_scheduler.h"
#endif

#ifdef CONFIG_SMARTBELL_BELL_OUTPUT_TEST
#include "bell_output_test.h"
#elif defined(CONFIG_SMARTBELL_UART_JSON)
#include "uart_transport.h"
#endif

#ifdef CONFIG_BT_BLUEDROID_ENABLED
static void prepare_pin_restart(void)
{
#ifdef CONFIG_SMARTBELL_SCHEDULER_ENABLED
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

#ifdef CONFIG_SMARTBELL_MODE_DEVELOPMENT
static void report_configuration(void)
{
    printf("[CONFIG] %s | Development | Firmware %s\n", BELL_PRODUCT_NAME, esp_app_get_description()->version);
    if (BELL_PRODUCT_MODEL[0] != '\0' || BELL_HARDWARE_REVISION[0] != '\0') {
        printf("[CONFIG] Model '%s', board revision '%s'\n", BELL_PRODUCT_MODEL, BELL_HARDWARE_REVISION);
    }
    printf("[CONFIG] LED GPIO%d active %d, relay GPIO%d active %d, recovery GPIO%d active %d, hold %d ms\n",
           BELL_LED_GPIO, BELL_LED_ACTIVE_LEVEL, BELL_RELAY_GPIO, BELL_RELAY_ACTIVE_LEVEL,
           BELL_SECURITY_RESET_GPIO, BELL_SECURITY_RESET_ACTIVE_LEVEL, BELL_SECURITY_RESET_HOLD_MS);
    printf("[CONFIG] RTC SDA GPIO%d, SCL GPIO%d, %d Hz, timeout %d ms\n",
           RTC_SDA_PIN, RTC_SCL_PIN, RTC_I2C_FREQUENCY, RTC_I2C_TIMEOUT);
#ifdef CONFIG_BT_BLUEDROID_ENABLED
    printf("[CONFIG] BLE preferred MTU %d\n", BELL_BLE_PREFERRED_MTU);
#endif
    printf("[CONFIG] Schedule capacity %d. Build-time validation passed.\n", BELL_MAX_SCHEDULES);
    fflush(stdout);
}

static void report_identity(esp_err_t error)
{
    if (error != ESP_OK) {
        printf("[IDENTITY] Initialization failed (%s)\n", esp_err_to_name(error));
    } else {
#ifdef CONFIG_SMARTBELL_BLE_AUTO_NAMING
        const char *naming = "automatic";
#else
        const char *naming = "legacy";
#endif
        printf("[IDENTITY] Device ID %s, BLE name %s (%s naming)\n",
               bell_identity_get_device_id(), bell_identity_get_ble_name(), naming);
    }
    fflush(stdout);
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

#ifdef CONFIG_SMARTBELL_MODE_DEVELOPMENT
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
#endif
}

void app_main(void)
{
#ifdef CONFIG_SMARTBELL_MODE_PRODUCTION
#ifdef CONFIG_LOG_DYNAMIC_LEVEL_CONTROL
    if (CONFIG_LOG_DEFAULT_LEVEL > ESP_LOG_WARN) {
        esp_log_level_set("*", ESP_LOG_WARN);
    }
#else
    _Static_assert(CONFIG_LOG_DEFAULT_LEVEL <= ESP_LOG_WARN,
                   "Set the SDK log level to Warning or enable dynamic log levels for Production");
#endif
#endif

    bell_config_report_strapping_pins();
#ifdef CONFIG_SMARTBELL_MODE_DEVELOPMENT
    report_configuration();
#ifdef CONFIG_SMARTBELL_SERIAL_APP_COMMANDS
    esp_log_set_vprintf(discard_diagnostic_log);
#else
    puts("[SMARTBELL] ESP-IDF firmware");
    puts("[SMARTBELL] System initialized");
    printf("[SMARTBELL] ESP-IDF version: %s\n", esp_get_idf_version());
    printf("[SMARTBELL] Available heap: %" PRIu32 " bytes\n", esp_get_free_heap_size());
#endif
#endif

    esp_err_t error = bell_output_init();
    if (error != ESP_OK) {
#ifdef CONFIG_SMARTBELL_SERIAL_APP_COMMANDS
        printf("[CONFIG] Bell output initialization failed (%s)\n", esp_err_to_name(error));
#else
        ESP_LOGE("SMARTBELL", "Bell output initialization failed: %s", esp_err_to_name(error));
#endif
        return;
    }

    report_rtc_at_startup();

    if (bell_storage_init() == ESP_OK) {
        if (bell_profiles_load() == ESP_OK) {
            bell_schedule_load();
#ifdef CONFIG_SMARTBELL_PROFILE_SCHEDULING
            bell_profile_scheduler_load();
            bell_scheduler_refresh_profile();
#endif
        }
        bell_holidays_load();
    }

#ifdef CONFIG_SMARTBELL_SCHEDULER_ENABLED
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

    esp_err_t identity_error = bell_identity_init();
#ifdef CONFIG_SMARTBELL_MODE_DEVELOPMENT
    report_identity(identity_error);
#endif
#ifdef CONFIG_BT_BLUEDROID_ENABLED
    error = bell_security_init();
    if (error == ESP_OK) {
        error = identity_error;
    }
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
#ifdef CONFIG_SMARTBELL_MODE_DEVELOPMENT
    if (error == ESP_OK) {
        ESP_LOGI("SMARTBELL", "Free heap after BLE setup: %" PRIu32 " bytes", esp_get_free_heap_size());
    }
#endif
    if (error != ESP_OK) {
        ESP_LOGW("SMARTBELL", "BLE unavailable: %s", esp_err_to_name(error));
    }
#else
    (void)identity_error;
#endif

#ifdef CONFIG_SMARTBELL_BELL_OUTPUT_TEST
    bell_output_test_run();
#elif defined(CONFIG_SMARTBELL_UART_JSON)
    error = uart_transport_run();
    if (error != ESP_OK) {
        ESP_LOGE("SMARTBELL", "UART JSON transport failed: %s", esp_err_to_name(error));
    }
#endif
}
