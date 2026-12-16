#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

typedef struct {
    uint16_t year;
    uint8_t month;
    uint8_t day;
    uint8_t hour;
    uint8_t minute;
    uint8_t second;
    uint8_t day_of_week; // Calculated from the date, Sunday = 0 through Saturday = 6.
} rtc_datetime_t;

typedef struct {
    bool available;
    bool calendar_valid;
    bool oscillator_stopped; // Latched DS3231 OSF. Meaningful when available is true.
    bool time_valid;
} rtc_status_t;

/** All functions take task-context calls. Initialize or re-probe without changing RTC state. */
esp_err_t rtc_driver_init(void);

/** Read local time. ESP_ERR_INVALID_RESPONSE means the clock is untrusted. Output is untouched on error. */
esp_err_t rtc_driver_get_time(rtc_datetime_t *datetime);

/** Set and verify local date/time in 2000–2099. The input weekday is ignored. */
esp_err_t rtc_driver_set_time(const rtc_datetime_t *datetime);

/** Read fresh hardware status. ESP_OK describes a readable device, even if its time is invalid. */
esp_err_t rtc_driver_get_status(rtc_status_t *status);

/** Return the last observed communication state without issuing an I2C transaction. */
bool rtc_driver_is_available(void);
