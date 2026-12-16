#pragma once

#include <stdbool.h>
#include "esp_err.h"

/** Initialize the controller and service once in startup task context. */
esp_err_t bell_ble_init(void);
/** Request advertising once the service is ready. */
esp_err_t bell_ble_start(void);
/** Revoke access and request an orderly disconnect and advertising stop. */
esp_err_t bell_ble_stop(void);
bool bell_ble_is_connected(void);
