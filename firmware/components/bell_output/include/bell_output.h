#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Initialize the inactive outputs and one-shot timer. Repeated initialization is safe. */
esp_err_t bell_output_init(void);

/** Start a timed ring. Returns ESP_ERR_INVALID_ARG for duration or ESP_ERR_INVALID_STATE if busy or uninitialized. */
esp_err_t bell_output_start(uint32_t duration_ms);

/** Turn both outputs off. Returns ESP_ERR_INVALID_STATE before initialization. */
esp_err_t bell_output_stop(void);

/** Return whether a ring is active. Call all four functions from task context. */
bool bell_output_is_ringing(void);

#ifdef __cplusplus
}
#endif
