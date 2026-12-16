#pragma once

#include <stddef.h>
#include <stdint.h>

#include "driver/i2c_master.h"

/** Initialize the shared master bus. Subsequent calls reuse it. */
esp_err_t i2c_bus_init(void);

/** Test a 7-bit address. An address NACK returns ESP_ERR_NOT_FOUND. */
esp_err_t i2c_bus_probe(uint8_t address, int timeout_ms);

/** Register one 7-bit device. Keep and reuse the returned handle for the application's lifetime. */
esp_err_t i2c_bus_add_device(uint8_t address, uint32_t clock_hz, i2c_master_dev_handle_t *device);

/** Read an 8-bit register address using a repeated START and a contiguous data read. */
esp_err_t i2c_bus_read_register(i2c_master_dev_handle_t device, uint8_t reg,
                                uint8_t *data, size_t size, int timeout_ms);

/** Write the register address and payload in one transaction. */
esp_err_t i2c_bus_write_register(i2c_master_dev_handle_t device, uint8_t reg,
                                 const uint8_t *data, size_t size, int timeout_ms);
