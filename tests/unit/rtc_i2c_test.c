#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <string.h>
#include <time.h>

#include "bell_config.h"
#include "i2c_bus.h"
#include "rtc_driver.h"
#include "test_case.h"

enum { STATUS_REG = 15, OSF = 0x80, CLOCK_REGS = 7 };
static struct mock_i2c_bus { int unused; } bus_token;
static struct mock_i2c_device { int unused; } device_token;
static uint8_t registers[STATUS_REG + 1];
static uint8_t last_clock_write[CLOCK_REGS];
static const uint8_t *next_readback;
static esp_err_t bus_error, probe_error, read_error, clock_write_error, status_write_error;
static bool retain_osf;
static unsigned buses, devices, probes, reads, clock_writes, status_writes;

esp_err_t i2c_new_master_bus(const i2c_master_bus_config_t *config, i2c_master_bus_handle_t *bus)
{
    assert(config->i2c_port == I2C_NUM_0 && config->sda_io_num == RTC_SDA_PIN && config->scl_io_num == RTC_SCL_PIN);
    assert(config->clk_source == I2C_CLK_SRC_DEFAULT && config->flags.enable_internal_pullup);
    ++buses;
    if (bus_error == ESP_OK) {
        *bus = &bus_token;
    }
    return bus_error;
}

esp_err_t i2c_master_bus_add_device(i2c_master_bus_handle_t bus, const i2c_device_config_t *config,
                                     i2c_master_dev_handle_t *device)
{
    assert(bus == &bus_token && config->device_address == 0x68 && config->dev_addr_length == I2C_ADDR_BIT_LEN_7);
    assert(config->scl_speed_hz == RTC_I2C_FREQUENCY);
    ++devices;
    *device = &device_token;
    return ESP_OK;
}

esp_err_t i2c_master_probe(i2c_master_bus_handle_t bus, uint16_t address, int timeout_ms)
{
    assert(bus == &bus_token && address == 0x68 && timeout_ms == RTC_I2C_TIMEOUT);
    ++probes;
    return probe_error;
}

esp_err_t i2c_master_transmit_receive(i2c_master_dev_handle_t device, const uint8_t *tx, size_t tx_size,
                                      uint8_t *rx, size_t rx_size, int timeout_ms)
{
    assert(device == &device_token && tx_size == 1 && timeout_ms == RTC_I2C_TIMEOUT);
    assert((*tx == 0 && rx_size == sizeof(registers)) || (*tx == STATUS_REG && rx_size == 1));
    ++reads;
    if (read_error == ESP_OK) {
        memcpy(rx, registers + *tx, rx_size);
    }
    return read_error;
}

esp_err_t i2c_master_multi_buffer_transmit(i2c_master_dev_handle_t device,
                                            i2c_master_transmit_multi_buffer_info_t *buffers,
                                            size_t count, int timeout_ms)
{
    assert(device == &device_token && count == 2 && buffers[0].buffer_size == 1 && timeout_ms == RTC_I2C_TIMEOUT);
    unsigned reg = *buffers[0].write_buffer;
    if (reg == 0) {
        assert(buffers[1].buffer_size == CLOCK_REGS);
        ++clock_writes;
        memcpy(last_clock_write, buffers[1].write_buffer, CLOCK_REGS);
        if (clock_write_error == ESP_OK) {
            memcpy(registers, next_readback ? next_readback : last_clock_write, CLOCK_REGS);
            next_readback = NULL;
        }
        return clock_write_error;
    }
    assert(reg == STATUS_REG && buffers[1].buffer_size == 1);
    ++status_writes;
    if (status_write_error == ESP_OK) {
        uint8_t value = *buffers[1].write_buffer;
        registers[STATUS_REG] = (value & 8) | (registers[STATUS_REG] & value & 3) | (retain_osf ? OSF : 0);
    }
    return status_write_error;
}

static void test_bus_and_missing_device(void)
{
    uint8_t data;
    assert(i2c_bus_probe(128, 50) == ESP_ERR_INVALID_ARG);
    assert(i2c_bus_probe(0x68, 0) == ESP_ERR_INVALID_ARG);
    assert(i2c_bus_add_device(0x68, 0, NULL) == ESP_ERR_INVALID_ARG);
    assert(i2c_bus_read_register(NULL, 0, &data, 1, 50) == ESP_ERR_INVALID_ARG);
    assert(i2c_bus_write_register(NULL, 0, &data, 1, 50) == ESP_ERR_INVALID_ARG);
    bus_error = ESP_ERR_NO_MEM;
    assert(rtc_driver_init() == ESP_ERR_NO_MEM && !rtc_driver_is_available());
    bus_error = ESP_OK;
    probe_error = ESP_ERR_NOT_FOUND;
    assert(rtc_driver_init() == ESP_ERR_NOT_FOUND && !rtc_driver_is_available());
    probe_error = ESP_OK;
    assert(rtc_driver_init() == ESP_OK && rtc_driver_is_available());
    assert(buses == 2 && devices == 1 && probes == 2 && reads == 0 && clock_writes == 0);
}

static uint8_t bcd(unsigned value)
{
    return (value / 10U) * 16U + value % 10U;
}

static void test_calendar_and_weekdays(void)
{
    struct tm first = {.tm_year = 100, .tm_mon = 0, .tm_mday = 1};
    const time_t start = 946684800;
    unsigned dates = 0;
    for (time_t epoch = start;; epoch += 86400) {
        struct tm expected;
        assert(gmtime_r(&epoch, &expected) == &expected);
        if (expected.tm_year == 200) {
            break;
        }
        if (dates == 0) {
            assert(expected.tm_year == first.tm_year && expected.tm_mon == first.tm_mon && expected.tm_mday == first.tm_mday);
        }
        uint8_t raw[] = {0x59, 0x58, 0x23, 0x01, bcd(expected.tm_mday), bcd(expected.tm_mon + 1),
                         bcd(expected.tm_year - 100)};
        memcpy(registers, raw, sizeof(raw));
        rtc_datetime_t actual;
        assert(rtc_driver_get_time(&actual) == ESP_OK);
        assert(actual.year == expected.tm_year + 1900 && actual.month == expected.tm_mon + 1 &&
               actual.day == expected.tm_mday && actual.day_of_week == expected.tm_wday);
        assert(actual.hour == 23 && actual.minute == 58 && actual.second == 59);
        ++dates;
    }
    assert(dates == 36525);
    printf("METRIC {\"rtc_calendar_dates\":%u}\n", dates);
}

static const uint8_t leap_day[CLOCK_REGS] = {0x56, 0x34, 0x12, 2, 0x29, 2, 0x28};

static void test_bad_registers_and_hour_modes(void)
{
    const struct { unsigned index; uint8_t value; } invalid[] = {
        {0, 0x6a}, {0, 0x60}, {1, 0x60}, {1, 0x0f}, {2, 0x24}, {2, 0x40}, {2, 0x53}, {2, 0x80},
        {4, 0x00}, {4, 0x30}, {5, 0x00}, {5, 0x13}, {5, 0x82}, {6, 0x23}, {6, 0xfa},
    };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        memcpy(registers, leap_day, CLOCK_REGS);
        registers[invalid[i].index] = invalid[i].value;
        rtc_datetime_t result = {.year = 65535};
        assert(rtc_driver_get_time(&result) == ESP_ERR_INVALID_RESPONSE && result.year == 65535);
        rtc_status_t status;
        assert(rtc_driver_get_status(&status) == ESP_OK && status.available && !status.calendar_valid && !status.time_valid);
    }
    memcpy(registers, leap_day, CLOCK_REGS);
    const uint8_t hour_modes[] = {0x52, 0x72, 0x61, 0x71};
    const uint8_t hours[] = {0, 12, 13, 23};
    for (size_t i = 0; i < sizeof(hours); ++i) {
        registers[2] = hour_modes[i];
        rtc_datetime_t result;
        assert(rtc_driver_get_time(&result) == ESP_OK && result.hour == hours[i]);
    }
}

static void test_io_timeout_and_recovery(void)
{
    memcpy(registers, leap_day, CLOCK_REGS);
    rtc_datetime_t value = {.year = 65535};
    rtc_status_t status;
    read_error = ESP_ERR_TIMEOUT;
    assert(rtc_driver_get_time(&value) == ESP_ERR_TIMEOUT && value.year == 65535);
    assert(!rtc_driver_is_available());
    assert(rtc_driver_get_status(&status) == ESP_ERR_TIMEOUT && !status.available);
    read_error = ESP_OK;
    assert(rtc_driver_get_time(&value) == ESP_OK && value.year == 2028 && rtc_driver_is_available());
    assert(buses == 2 && devices == 1);
}

static void test_verified_sync_and_oscillator_stop(void)
{
    rtc_datetime_t input = {.year = 2028, .month = 2, .day = 29, .hour = 12, .minute = 34, .second = 56, .day_of_week = 5};
    rtc_status_t status;
    registers[STATUS_REG] = OSF | 8 | 1;
    assert(rtc_driver_get_status(&status) == ESP_OK && status.calendar_valid && status.oscillator_stopped && !status.time_valid);
    assert(rtc_driver_get_time(&input) == ESP_ERR_INVALID_RESPONSE);
    assert(rtc_driver_set_time(&input) == ESP_OK);
    assert(memcmp(leap_day, last_clock_write, CLOCK_REGS) == 0 && status_writes == 1);
    assert(registers[STATUS_REG] == (8 | 1));
    assert(rtc_driver_get_status(&status) == ESP_OK && !status.oscillator_stopped && status.time_valid);

    unsigned before = clock_writes;
    const rtc_datetime_t invalid[] = {
        {.year = 1999, .month = 1, .day = 1}, {.year = 2100, .month = 1, .day = 1},
        {.year = 2027, .month = 2, .day = 29}, {.year = 2028, .month = 4, .day = 31},
        {.year = 2028, .month = 1, .day = 1, .hour = 24}, {.year = 2028, .month = 1, .day = 1, .minute = 60},
        {.year = 2028, .month = 1, .day = 1, .second = 60},
    };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        assert(rtc_driver_set_time(&invalid[i]) == ESP_ERR_INVALID_ARG && clock_writes == before);
    }
    assert(rtc_driver_set_time(NULL) == ESP_ERR_INVALID_ARG && rtc_driver_get_time(NULL) == ESP_ERR_INVALID_ARG);
}

static void test_write_readback_rollovers(void)
{
    const struct { unsigned year, month, day; uint8_t next[CLOCK_REGS]; } dates[] = {
        {2028, 2, 28, {0, 0, 0, 2, 0x29, 2, 0x28}},
        {2028, 2, 29, {0, 0, 0, 3, 1, 3, 0x28}},
        {2027, 2, 28, {0, 0, 0, 1, 1, 3, 0x27}},
        {2026, 4, 30, {0, 0, 0, 5, 1, 5, 0x26}},
        {2026, 12, 31, {0, 0, 0, 5, 1, 1, 0x27}},
        {2099, 12, 30, {0, 0, 0, 4, 0x31, 0x12, 0x99}},
    };
    for (size_t i = 0; i < sizeof(dates) / sizeof(dates[0]); ++i) {
        rtc_datetime_t time = {.year = dates[i].year, .month = dates[i].month, .day = dates[i].day,
                               .hour = 23, .minute = 59, .second = 59};
        next_readback = dates[i].next;
        assert(rtc_driver_set_time(&time) == ESP_OK);
        assert(last_clock_write[0] == 0x59 && last_clock_write[1] == 0x59 && last_clock_write[2] == 0x23);
        assert(last_clock_write[4] == bcd(dates[i].day) && last_clock_write[5] == bcd(dates[i].month));
    }
    rtc_datetime_t lower = {.year = 2000, .month = 1, .day = 1};
    assert(rtc_driver_set_time(&lower) == ESP_OK && last_clock_write[3] == 6 && last_clock_write[6] == 0);
}

static void test_failed_set_remains_untrusted(void)
{
    const rtc_datetime_t input = {.year = 2028, .month = 2, .day = 29, .hour = 12, .minute = 34, .second = 56};
    rtc_datetime_t actual;
    clock_write_error = ESP_ERR_TIMEOUT;
    assert(rtc_driver_set_time(&input) == ESP_ERR_TIMEOUT);
    clock_write_error = ESP_OK;
    assert(rtc_driver_get_time(&actual) == ESP_ERR_INVALID_RESPONSE);
    read_error = ESP_ERR_TIMEOUT;
    assert(rtc_driver_set_time(&input) == ESP_ERR_TIMEOUT);
    read_error = ESP_OK;
    assert(rtc_driver_get_time(&actual) == ESP_ERR_INVALID_RESPONSE);
    static const uint8_t wrong_weekday[] = {0x56, 0x34, 0x12, 4, 0x29, 2, 0x28};
    next_readback = wrong_weekday;
    assert(rtc_driver_set_time(&input) == ESP_ERR_INVALID_RESPONSE);
    registers[STATUS_REG] |= OSF;
    status_write_error = ESP_FAIL;
    assert(rtc_driver_set_time(&input) == ESP_FAIL && (registers[STATUS_REG] & OSF));
    status_write_error = ESP_OK;
    retain_osf = true;
    assert(rtc_driver_set_time(&input) == ESP_ERR_INVALID_RESPONSE);
    retain_osf = false;
    assert(rtc_driver_set_time(&input) == ESP_OK && rtc_driver_get_time(&actual) == ESP_OK);
}

int main(void)
{
    RUN_CASE(test_bus_and_missing_device);
    RUN_CASE(test_calendar_and_weekdays);
    RUN_CASE(test_bad_registers_and_hour_modes);
    RUN_CASE(test_io_timeout_and_recovery);
    RUN_CASE(test_verified_sync_and_oscillator_stop);
    RUN_CASE(test_write_readback_rollovers);
    RUN_CASE(test_failed_set_remains_untrusted);
}
