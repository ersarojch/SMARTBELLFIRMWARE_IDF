#include "bell_output_test.h"

#include <errno.h>
#include <string.h>
#include <unistd.h>

#include "bell_config.h"
#include "bell_output.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "rtc_driver.h"

static const char *const TAG = "BELL_TEST";

static void run_bell_command(char command)
{
    switch (command) {
    case '1':
        bell_output_start(BELL_MIN_DURATION_MS);
        break;
    case '3':
        bell_output_start(BELL_BENCH_RING_DURATION_MS);
        break;
    case '5':
        bell_output_start(5000);
        break;
    case 's':
        bell_output_stop();
        break;
    case '?':
        ESP_LOGI(TAG, "Ringing: %s", bell_output_is_ringing() ? "yes" : "no");
        break;
    case 'i':
        bell_output_start(BELL_MIN_DURATION_MS - 1);
        break;
    case 'o':
        bell_output_start(BELL_MAX_DURATION_MS + 1);
        break;
    default:
        ESP_LOGW(TAG, "Unknown test command");
        break;
    }
}

static unsigned read_digits(const char *text, size_t length)
{
    unsigned number = 0;
    for (size_t i = 0; i < length; ++i) {
        number = number * 10U + (unsigned)(text[i] - '0');
    }
    return number;
}

static bool parse_datetime(const char *text, rtc_datetime_t *datetime)
{
    static const char pattern[] = "0000-00-00T00:00:00";
    if (strlen(text) != sizeof(pattern) - 1) {
        return false;
    }
    for (size_t i = 0; i < sizeof(pattern) - 1; ++i) {
        if (pattern[i] == '0' ? (text[i] < '0' || text[i] > '9') : (text[i] != pattern[i])) {
            return false;
        }
    }
    *datetime = (rtc_datetime_t){
        .year = read_digits(text, 4),
        .month = read_digits(text + 5, 2),
        .day = read_digits(text + 8, 2),
        .hour = read_digits(text + 11, 2),
        .minute = read_digits(text + 14, 2),
        .second = read_digits(text + 17, 2),
    };
    return true;
}

static void rtc_read_command(void)
{
    rtc_datetime_t time;
    esp_err_t error = rtc_driver_get_time(&time);
    if (error == ESP_OK) {
        ESP_LOGI("RTC", "%04u-%02u-%02uT%02u:%02u:%02u weekday=%u (Sun=0)",
                 time.year, time.month, time.day, time.hour, time.minute, time.second, time.day_of_week);
    } else if (error == ESP_ERR_INVALID_RESPONSE) {
        ESP_LOGW("RTC", "Clock validity not confirmed. Check RTC_STATUS.");
    } else {
        ESP_LOGW("RTC", "I2C transaction failed: %s", esp_err_to_name(error));
    }
}

static void rtc_set_command(const char *input)
{
    rtc_datetime_t time;
    esp_err_t error = parse_datetime(input, &time) ? rtc_driver_set_time(&time) : ESP_ERR_INVALID_ARG;
    if (error == ESP_OK) {
        ESP_LOGI("RTC", "Time set and verified");
    } else if (error == ESP_ERR_INVALID_ARG) {
        ESP_LOGW("RTC", "Invalid date or time. Use RTC_SET YYYY-MM-DDTHH:MM:SS (2000-2099).");
    } else if (error == ESP_ERR_INVALID_RESPONSE) {
        ESP_LOGW("RTC", "Clock validity not confirmed after write");
    } else {
        ESP_LOGW("RTC", "I2C transaction failed while setting time: %s", esp_err_to_name(error));
    }
}

static void rtc_status_command(void)
{
    rtc_status_t status;
    esp_err_t error = rtc_driver_get_status(&status);
    if (error != ESP_OK) {
        ESP_LOGW("RTC", "Available: no, Time valid: no, OSF: unknown (%s)", esp_err_to_name(error));
        return;
    }
    ESP_LOGI("RTC", "Available: %s, Calendar valid: %s, OSF: %s, Time valid: %s",
             status.available ? "yes" : "no", status.calendar_valid ? "yes" : "no",
             status.oscillator_stopped ? "set" : "clear", status.time_valid ? "yes" : "no");
}

static void rtc_probe_command(void)
{
    esp_err_t error = rtc_driver_init();
    if (error == ESP_OK) {
        ESP_LOGI("RTC", "DS3231 detected at address 0x%02X", RTC_I2C_ADDRESS);
    } else if (error == ESP_ERR_NOT_FOUND) {
        ESP_LOGW("RTC", "DS3231 not detected at address 0x%02X", RTC_I2C_ADDRESS);
    } else {
        ESP_LOGW("RTC", "I2C probe failed: %s", esp_err_to_name(error));
    }
}

static void run_command(const char *command)
{
    if (command[1] == '\0') {
        run_bell_command(command[0]);
    } else if (strcmp(command, "RTC_READ") == 0) {
        rtc_read_command();
    } else if (strcmp(command, "RTC_STATUS") == 0) {
        rtc_status_command();
    } else if (strcmp(command, "RTC_PROBE") == 0) {
        rtc_probe_command();
    } else if (strncmp(command, "RTC_SET ", sizeof("RTC_SET ") - 1) == 0) {
        rtc_set_command(command + sizeof("RTC_SET ") - 1);
    } else {
        ESP_LOGW(TAG, "Unknown test command");
    }
}

void bell_output_test_run(void)
{
    ESP_LOGI(TAG, "UART test enabled. Send one command followed by Enter.");
    ESP_LOGI(TAG, "1/3/5=ring seconds, s=stop, ?=status, i/o=invalid duration");
    ESP_LOGI(TAG, "RTC_READ, RTC_STATUS, RTC_PROBE, RTC_SET YYYY-MM-DDTHH:MM:SS");

    char line[32];
    size_t length = 0;
    bool discarded = false;
    for (;;) {
        char byte;
        ssize_t received = read(STDIN_FILENO, &byte, 1);
        if (received != 1) {
            if (received < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                ESP_LOGE(TAG, "Console read failed (%d)", errno);
                return;
            }
            vTaskDelay(1);
            continue;
        }

        if (byte == '\r' || byte == '\n') {
            if (discarded) {
                ESP_LOGW(TAG, "Invalid or overlong test line");
            } else if (length > 0) {
                line[length] = '\0';
                run_command(line);
            }
            length = 0;
            discarded = false;
        } else if (!discarded) {
            if (length == sizeof(line) - 1 || byte < ' ' || byte > '~') {
                discarded = true;
            } else {
                line[length++] = byte;
            }
        }
    }
}
