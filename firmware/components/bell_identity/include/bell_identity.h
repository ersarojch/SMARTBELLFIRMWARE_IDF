#pragma once

#include <stdbool.h>

#include "esp_err.h"

/* Initialize from app_main before starting consumers. A successful result is cached. */
esp_err_t bell_identity_init(void);

/* These public labels are available for the rest of the boot once initialized. */
bool bell_identity_is_ready(void);
const char *bell_identity_get_device_id(void);
const char *bell_identity_get_ble_name(void);
