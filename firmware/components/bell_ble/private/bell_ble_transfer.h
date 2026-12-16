#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "bell_config.h"

#define BELL_BLE_ERROR_TOO_LARGE "@ERROR:TOO_LARGE"

typedef enum {
    BELL_BLE_TRANSFER_NONE,
    BELL_BLE_TRANSFER_COMMAND,
    BELL_BLE_TRANSFER_FRAME,
    BELL_BLE_TRANSFER_DONE,
    BELL_BLE_TRANSFER_NOTIFY_ONLY,
} bell_ble_action_t;

typedef struct {
    bell_ble_action_t action;
    const char *bytes;
    size_t length;
} bell_ble_transfer_result_t;

typedef enum {
    BELL_BLE_RX_IDLE,
    BELL_BLE_RX_ASSEMBLING,
    BELL_BLE_RX_DISCARDING,
} bell_ble_rx_state_t;

// One instance, owned by the worker for the current authenticated session.
typedef struct {
    char request[BELL_BLE_MAX_JSON_BYTES];
    char response[BELL_BLE_RESPONSE_BUFFER_BYTES];
    char frame[BELL_BLE_SHORT_TX_BYTES + 1];
    bell_ble_rx_state_t rx_state;
    size_t rx_length;
    int64_t rx_activity_ms;
    size_t tx_length;
    size_t tx_offset;
    unsigned tx_sequence;
    int64_t tx_activity_ms;
} bell_ble_transfer_t;

// Reset all in-flight state on cancellation or a session change.
bool bell_ble_transfer_reset(bell_ble_transfer_t *transfer);
void bell_ble_transfer_expire(bell_ble_transfer_t *transfer, int64_t now_ms);
void bell_ble_transfer_rx_lost(bell_ble_transfer_t *transfer, int64_t now_ms);

// The caller consumes the borrowed result before the input or transfer buffers are reused.
bell_ble_transfer_result_t bell_ble_transfer_receive(bell_ble_transfer_t *transfer, const char *bytes,
                                                    size_t length, size_t tx_limit, int64_t now_ms, bool restarting);
// The caller serializes the shared command reply into transfer->response before calling this.
bell_ble_transfer_result_t bell_ble_transfer_reply(bell_ble_transfer_t *transfer, size_t length,
                                                  size_t tx_limit, int64_t now_ms);
