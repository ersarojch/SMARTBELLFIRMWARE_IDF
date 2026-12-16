#pragma once

#include "esp_err.h"

/** Install the console UART receiver and serve requests in the calling task. Call once. */
esp_err_t uart_transport_run(void);
