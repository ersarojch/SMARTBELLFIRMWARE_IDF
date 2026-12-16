#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"

typedef enum {
    BELL_TRANSPORT_UART,
    BELL_TRANSPORT_BLE,
} bell_command_transport_t;

typedef struct {
    bell_command_transport_t transport;
    bool authenticated; // Relevant for BLE. The caller derives this from link security.
    bool pin_change_required; // Relevant for BLE. Read from the validated security configuration.
} bell_command_context_t;

enum { BELL_COMMAND_MIN_RESPONSE_CAPACITY = 128 };

/**
 * Process one JSON request in task context. The caller owns disjoint input and output buffers.
 * A request need not be NUL-terminated. An ESP_OK result supplies a NUL-terminated JSON reply
 * (including command errors), with response_length excluding the NUL and any transport framing.
 * Invalid arguments, insufficient minimum capacity and unauthorized access are rejected before dispatch.
 * Unauthenticated BLE is denied without a reply. For BLE, a reply that exceeds the available
 * capacity or protocol limit returns ESP_ERR_INVALID_SIZE with no response bytes. BLE transports
 * should supply BELL_BLE_RESPONSE_BUFFER_BYTES so normal command acknowledgments always fit.
 */
esp_err_t bell_commands_process(const char *request, size_t request_length,
                                const bell_command_context_t *context,
                                char *response, size_t response_capacity, size_t *response_length);
