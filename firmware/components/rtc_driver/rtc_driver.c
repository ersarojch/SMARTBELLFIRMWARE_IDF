#include "rtc_driver.h"

#include <pthread.h>

#include "bell_config.h"
#include "i2c_bus.h"

enum {
    DS3231_TIME_REG = 0x00,
    DS3231_STATUS_REG = 0x0f,
    DS3231_TIME_BYTES = 7,
    DS3231_HOUR_12_MODE = 1 << 6,
    DS3231_HOUR_PM = 1 << 5,
    DS3231_MONTH_CENTURY = 1 << 7,
    DS3231_STATUS_OSF = 1 << 7,
    DS3231_STATUS_EN32KHZ = 1 << 3,
    DS3231_STATUS_ALARM_FLAGS = 3,
    RTC_FIRST_YEAR = 2000,
    RTC_LAST_YEAR = 2099,
};

static pthread_mutex_t rtc_mutex = PTHREAD_MUTEX_INITIALIZER;
static i2c_master_dev_handle_t device;
static bool available;
static bool unverified_write;

static bool is_leap_year(uint16_t year)
{
    return year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
}

static uint8_t days_in_month(uint16_t year, uint8_t month)
{
    static const uint8_t lengths[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    return lengths[month - 1] + (month == 2 && is_leap_year(year));
}

static bool valid_datetime(const rtc_datetime_t *datetime)
{
    return datetime->year >= RTC_FIRST_YEAR && datetime->year <= RTC_LAST_YEAR &&
           datetime->month >= 1 && datetime->month <= 12 && datetime->day >= 1 &&
           datetime->day <= days_in_month(datetime->year, datetime->month) &&
           datetime->hour <= 23 && datetime->minute <= 59 && datetime->second <= 59;
}

static uint32_t days_since_2000(const rtc_datetime_t *datetime)
{
    unsigned years = datetime->year - RTC_FIRST_YEAR;
    // The supported century starts with a leap year and has no skipped leap years.
    uint32_t days = years * 365U + (years + 3U) / 4U + datetime->day - 1U;
    for (uint8_t month = 1; month < datetime->month; ++month) {
        days += days_in_month(datetime->year, month);
    }
    return days;
}

static uint32_t seconds_since_2000(const rtc_datetime_t *datetime)
{
    return days_since_2000(datetime) * 86400U + datetime->hour * 3600U +
           datetime->minute * 60U + datetime->second;
}

static uint8_t weekday(const rtc_datetime_t *datetime)
{
    // 2000-01-01 was a Saturday.
    return (days_since_2000(datetime) + 6U) % 7U;
}

static uint8_t weekday_register(const rtc_datetime_t *datetime)
{
    uint8_t day = weekday(datetime);
    return day == 0 ? 7 : day;
}

static uint8_t encode_bcd(uint8_t value)
{
    return ((value / 10) << 4) | (value % 10);
}

static bool decode_bcd(uint8_t raw, uint8_t *value)
{
    unsigned tens = raw >> 4;
    unsigned ones = raw & 0x0f;
    if (tens > 9 || ones > 9) {
        return false;
    }
    *value = tens * 10 + ones;
    return true;
}

static bool decode_hour(uint8_t raw, uint8_t *hour)
{
    if (raw & 0x80) {
        return false;
    }
    if (!(raw & DS3231_HOUR_12_MODE)) {
        return decode_bcd(raw, hour);
    }

    uint8_t hour12;
    if (!decode_bcd(raw & 0x1f, &hour12) || hour12 < 1 || hour12 > 12) {
        return false;
    }
    *hour = hour12 % 12U + ((raw & DS3231_HOUR_PM) ? 12U : 0U);
    return true;
}

static bool decode_datetime(const uint8_t *registers, rtc_datetime_t *datetime)
{
    uint8_t year;
    if ((registers[5] & DS3231_MONTH_CENTURY) ||
        !decode_bcd(registers[0], &datetime->second) ||
        !decode_bcd(registers[1], &datetime->minute) ||
        !decode_hour(registers[2], &datetime->hour) ||
        !decode_bcd(registers[4], &datetime->day) ||
        !decode_bcd(registers[5], &datetime->month) ||
        !decode_bcd(registers[6], &year)) {
        return false;
    }

    datetime->year = RTC_FIRST_YEAR + year;
    if (!valid_datetime(datetime)) {
        return false;
    }
    datetime->day_of_week = weekday(datetime);
    return true;
}

// Only called with rtc_mutex held. Keep the handle even when the chip stops responding.
static esp_err_t ensure_device(void)
{
    if (device != NULL) {
        return ESP_OK;
    }
    esp_err_t error = i2c_bus_init();
    if (error != ESP_OK) {
        return error;
    }
    return i2c_bus_add_device(RTC_I2C_ADDRESS, RTC_I2C_FREQUENCY, &device);
}

static esp_err_t read_registers(uint8_t reg, uint8_t *data, size_t size)
{
    esp_err_t error = ensure_device();
    if (error == ESP_OK) {
        error = i2c_bus_read_register(device, reg, data, size, RTC_I2C_TIMEOUT);
    }
    available = error == ESP_OK;
    return error;
}

static esp_err_t write_registers(uint8_t reg, const uint8_t *data, size_t size)
{
    esp_err_t error = i2c_bus_write_register(device, reg, data, size, RTC_I2C_TIMEOUT);
    available = error == ESP_OK;
    return error;
}

static esp_err_t read_snapshot(rtc_datetime_t *datetime, rtc_status_t *status)
{
    // One burst keeps calendar fields in the same DS3231 snapshot and includes OSF.
    uint8_t registers[DS3231_STATUS_REG + 1];
    esp_err_t error = read_registers(DS3231_TIME_REG, registers, sizeof(registers));
    if (error != ESP_OK) {
        return error;
    }
    status->available = true;
    status->oscillator_stopped = (registers[DS3231_STATUS_REG] & DS3231_STATUS_OSF) != 0;
    status->calendar_valid = decode_datetime(registers, datetime);
    status->time_valid = status->calendar_valid && !status->oscillator_stopped && !unverified_write;
    return ESP_OK;
}

static esp_err_t set_time_locked(const rtc_datetime_t *datetime)
{
    esp_err_t error = ensure_device();
    if (error != ESP_OK) {
        available = false;
        return error;
    }

    const uint8_t write_data[DS3231_TIME_BYTES] = {
        encode_bcd(datetime->second), encode_bcd(datetime->minute), encode_bcd(datetime->hour),
        weekday_register(datetime), encode_bcd(datetime->day), encode_bcd(datetime->month),
        encode_bcd(datetime->year - RTC_FIRST_YEAR),
    };
    unverified_write = true;
    error = write_registers(DS3231_TIME_REG, write_data, sizeof(write_data));
    if (error != ESP_OK) {
        return error;
    }

    uint8_t readback[DS3231_STATUS_REG + 1];
    error = read_registers(DS3231_TIME_REG, readback, sizeof(readback));
    if (error != ESP_OK) {
        return error;
    }
    rtc_datetime_t actual;
    if (!decode_datetime(readback, &actual) || (readback[2] & DS3231_HOUR_12_MODE) ||
        readback[3] != weekday_register(&actual)) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    uint32_t expected = seconds_since_2000(datetime);
    uint32_t observed = seconds_since_2000(&actual);
    if (observed != expected && observed != expected + 1U) {
        return ESP_ERR_INVALID_RESPONSE;
    }

    if (readback[DS3231_STATUS_REG] & DS3231_STATUS_OSF) {
        // Alarm flags are cleared by writing zero. Writing ones leaves their values intact.
        uint8_t status = (readback[DS3231_STATUS_REG] & DS3231_STATUS_EN32KHZ) | DS3231_STATUS_ALARM_FLAGS;
        error = write_registers(DS3231_STATUS_REG, &status, 1);
        if (error != ESP_OK) {
            return error;
        }
        error = read_registers(DS3231_STATUS_REG, &status, 1);
        if (error != ESP_OK) {
            return error;
        }
        if (status & DS3231_STATUS_OSF) {
            return ESP_ERR_INVALID_RESPONSE;
        }
    }

    unverified_write = false;
    return ESP_OK;
}

esp_err_t rtc_driver_init(void)
{
    if (pthread_mutex_lock(&rtc_mutex) != 0) {
        return ESP_FAIL;
    }
    esp_err_t error = ensure_device();
    if (error == ESP_OK) {
        error = i2c_bus_probe(RTC_I2C_ADDRESS, RTC_I2C_TIMEOUT);
    }
    available = error == ESP_OK;
    pthread_mutex_unlock(&rtc_mutex);
    return error;
}

esp_err_t rtc_driver_get_time(rtc_datetime_t *datetime)
{
    if (datetime == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (pthread_mutex_lock(&rtc_mutex) != 0) {
        return ESP_FAIL;
    }
    rtc_datetime_t candidate;
    rtc_status_t status = {0};
    esp_err_t error = read_snapshot(&candidate, &status);
    if (error == ESP_OK) {
        if (status.time_valid) {
            *datetime = candidate;
        } else {
            error = ESP_ERR_INVALID_RESPONSE;
        }
    }
    pthread_mutex_unlock(&rtc_mutex);
    return error;
}

esp_err_t rtc_driver_set_time(const rtc_datetime_t *datetime)
{
    if (datetime == NULL || !valid_datetime(datetime)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (pthread_mutex_lock(&rtc_mutex) != 0) {
        return ESP_FAIL;
    }
    esp_err_t error = set_time_locked(datetime);
    pthread_mutex_unlock(&rtc_mutex);
    return error;
}

esp_err_t rtc_driver_get_status(rtc_status_t *status)
{
    if (status == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *status = (rtc_status_t){0};
    if (pthread_mutex_lock(&rtc_mutex) != 0) {
        return ESP_FAIL;
    }
    rtc_datetime_t datetime;
    esp_err_t error = read_snapshot(&datetime, status);
    pthread_mutex_unlock(&rtc_mutex);
    return error;
}

bool rtc_driver_is_available(void)
{
    if (pthread_mutex_lock(&rtc_mutex) != 0) {
        return false;
    }
    bool detected = available;
    pthread_mutex_unlock(&rtc_mutex);
    return detected;
}
