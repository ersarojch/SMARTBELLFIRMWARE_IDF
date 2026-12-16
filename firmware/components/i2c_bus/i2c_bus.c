#include "i2c_bus.h"

#include <pthread.h>

#include "bell_config.h"
#include "esp_log.h"

static const char *const TAG = "I2C";
static pthread_mutex_t bus_mutex = PTHREAD_MUTEX_INITIALIZER;
static i2c_master_bus_handle_t bus;

esp_err_t i2c_bus_init(void)
{
    if (pthread_mutex_lock(&bus_mutex) != 0) {
        return ESP_FAIL;
    }
    if (bus != NULL) {
        pthread_mutex_unlock(&bus_mutex);
        return ESP_OK;
    }

    const i2c_master_bus_config_t config = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = RTC_SDA_PIN,
        .scl_io_num = RTC_SCL_PIN,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    esp_err_t error = i2c_new_master_bus(&config, &bus);
    pthread_mutex_unlock(&bus_mutex);
    if (error == ESP_OK) {
        ESP_LOGI(TAG, "Bus initialized");
        ESP_LOGI(TAG, "SDA=%d SCL=%d", RTC_SDA_PIN, RTC_SCL_PIN);
    } else {
        ESP_LOGE(TAG, "Bus initialization failed: %s", esp_err_to_name(error));
    }
    return error;
}

esp_err_t i2c_bus_probe(uint8_t address, int timeout_ms)
{
    if (address > 0x7f || timeout_ms <= 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (pthread_mutex_lock(&bus_mutex) != 0) {
        return ESP_FAIL;
    }
    esp_err_t error = bus != NULL ? i2c_master_probe(bus, address, timeout_ms) : ESP_ERR_INVALID_STATE;
    pthread_mutex_unlock(&bus_mutex);
    return error;
}

esp_err_t i2c_bus_add_device(uint8_t address, uint32_t clock_hz, i2c_master_dev_handle_t *device)
{
    if (address > 0x7f || clock_hz == 0 || device == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    const i2c_device_config_t config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = address,
        .scl_speed_hz = clock_hz,
    };
    if (pthread_mutex_lock(&bus_mutex) != 0) {
        return ESP_FAIL;
    }
    esp_err_t error = bus != NULL ? i2c_master_bus_add_device(bus, &config, device) : ESP_ERR_INVALID_STATE;
    pthread_mutex_unlock(&bus_mutex);
    return error;
}

esp_err_t i2c_bus_read_register(i2c_master_dev_handle_t device, uint8_t reg,
                                uint8_t *data, size_t size, int timeout_ms)
{
    if (device == NULL || data == NULL || size == 0 || timeout_ms <= 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (pthread_mutex_lock(&bus_mutex) != 0) {
        return ESP_FAIL;
    }
    esp_err_t error = i2c_master_transmit_receive(device, &reg, 1, data, size, timeout_ms);
    pthread_mutex_unlock(&bus_mutex);
    return error;
}

esp_err_t i2c_bus_write_register(i2c_master_dev_handle_t device, uint8_t reg,
                                 const uint8_t *data, size_t size, int timeout_ms)
{
    if (device == NULL || data == NULL || size == 0 || timeout_ms <= 0) {
        return ESP_ERR_INVALID_ARG;
    }
    i2c_master_transmit_multi_buffer_info_t buffers[] = {
        { .write_buffer = &reg, .buffer_size = 1 },
        { .write_buffer = data, .buffer_size = size },
    };
    if (pthread_mutex_lock(&bus_mutex) != 0) {
        return ESP_FAIL;
    }
    esp_err_t error = i2c_master_multi_buffer_transmit(device, buffers, 2, timeout_ms);
    pthread_mutex_unlock(&bus_mutex);
    return error;
}
