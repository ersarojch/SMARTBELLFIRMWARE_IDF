#include "bell_ble_transfer.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"

static const char *const RX_TAG = "BLE_RX";
static const char *const TX_TAG = "BLE_TX";

static void reset_rx(bell_ble_transfer_t *transfer)
{
    transfer->rx_state = BELL_BLE_RX_IDLE;
    transfer->rx_length = 0;
}

static void reset_tx(bell_ble_transfer_t *transfer)
{
    transfer->tx_length = 0;
    transfer->tx_offset = 0;
    transfer->tx_sequence = 0;
}

bool bell_ble_transfer_reset(bell_ble_transfer_t *transfer)
{
    bool active = transfer->rx_state != BELL_BLE_RX_IDLE || transfer->tx_length > 0;
    reset_rx(transfer);
    reset_tx(transfer);
    return active;
}

void bell_ble_transfer_expire(bell_ble_transfer_t *transfer, int64_t now_ms)
{
    if (transfer->rx_state != BELL_BLE_RX_IDLE && now_ms - transfer->rx_activity_ms > BELL_BLE_RX_IDLE_MS) {
        reset_rx(transfer);
        ESP_LOGW(RX_TAG, "Transfer timeout");
    }
    if (transfer->tx_length > 0 && now_ms - transfer->tx_activity_ms > BELL_BLE_TX_IDLE_MS) {
        reset_tx(transfer);
        ESP_LOGW(TX_TAG, "Transfer timeout");
    }
}

void bell_ble_transfer_rx_lost(bell_ble_transfer_t *transfer, int64_t now_ms)
{
    if (transfer->tx_length == 0) {
        transfer->rx_state = BELL_BLE_RX_DISCARDING;
        transfer->rx_length = 0;
        transfer->rx_activity_ms = now_ms;
        ESP_LOGW(RX_TAG, "Discarding incomplete request after an RX write was lost");
    }
}

static bell_ble_transfer_result_t text_frame(const char *text)
{
    return (bell_ble_transfer_result_t){BELL_BLE_TRANSFER_FRAME, text, strlen(text)};
}

static bool control_is(const char *bytes, size_t length, const char *token)
{
    return length == strlen(token) && memcmp(bytes, token, length) == 0;
}

static bell_ble_transfer_result_t next_frame(bell_ble_transfer_t *transfer, size_t limit, int64_t now_ms)
{
    if (transfer->rx_state == BELL_BLE_RX_ASSEMBLING) {
        return text_frame("@ERROR:RX_IN_PROGRESS");
    }
    if (transfer->tx_length == 0) {
        ESP_LOGD(TX_TAG, "Unexpected @NEXT");
        return text_frame("@ERROR:NO_RESPONSE");
    }
    if (transfer->tx_offset == transfer->tx_length) {
        reset_tx(transfer);
        static const char done[] = "@DONE";
        return (bell_ble_transfer_result_t){BELL_BLE_TRANSFER_DONE, done, sizeof(done) - 1};
    }

    unsigned sequence = transfer->tx_sequence + 1;
    int prefix = snprintf(transfer->frame, sizeof(transfer->frame), "@DATA:%u:", sequence);
    if (prefix < 0 || (size_t)prefix >= limit || (size_t)prefix >= sizeof(transfer->frame)) {
        return text_frame("@ERROR:MTU");
    }
    size_t length = transfer->tx_length - transfer->tx_offset;
    size_t capacity = limit - (size_t)prefix;
    if (length > capacity) {
        length = capacity;
    }
    memcpy(transfer->frame + prefix, transfer->response + transfer->tx_offset, length);
    transfer->tx_offset += length;
    transfer->tx_sequence = sequence;
    transfer->tx_activity_ms = now_ms;
    ESP_LOGD(TX_TAG, "Chunk prepared: sequence=%u, %zu/%zu bytes",
             sequence, transfer->tx_offset, transfer->tx_length);
    return (bell_ble_transfer_result_t){BELL_BLE_TRANSFER_FRAME, transfer->frame, (size_t)prefix + length};
}

bell_ble_transfer_result_t bell_ble_transfer_receive(bell_ble_transfer_t *transfer, const char *bytes,
                                                    size_t length, size_t tx_limit, int64_t now_ms, bool restarting)
{
    const char *control = bytes;
    size_t control_length = length;
    while (control_length > 0 && isspace((unsigned char)control[0])) {
        ++control;
        --control_length;
    }
    while (control_length > 0 && isspace((unsigned char)control[control_length - 1])) {
        --control_length;
    }

    if (control_is(control, control_length, "@NEXT")) {
        size_t limit = tx_limit < BELL_BLE_SHORT_TX_BYTES ? tx_limit : BELL_BLE_SHORT_TX_BYTES;
        bool preserve_cached_reply = restarting && transfer->tx_length == 0;
        bell_ble_transfer_result_t result = next_frame(transfer, limit, now_ms);
        if (preserve_cached_reply) {
            result.action = BELL_BLE_TRANSFER_NOTIFY_ONLY;
        }
        return result;
    }
    if (restarting) {
        static const char message[] = "@ERROR:RESTARTING";
        // Keep the PIN acknowledgment readable during the reply grace period.
        return (bell_ble_transfer_result_t){BELL_BLE_TRANSFER_NOTIFY_ONLY, message, sizeof(message) - 1};
    }
    if (control_is(control, control_length, "@CANCEL")) {
        bell_ble_transfer_reset(transfer);
        ESP_LOGI("BLE", "Transfers cancelled");
        return (bell_ble_transfer_result_t){0};
    }
    if (transfer->tx_length > 0) {
        return text_frame("@ERROR:TX_BUSY");
    }
    if (control_is(control, control_length, "@BEGIN")) {
        transfer->rx_state = BELL_BLE_RX_ASSEMBLING;
        transfer->rx_length = 0;
        transfer->rx_activity_ms = now_ms;
        ESP_LOGI(RX_TAG, "Multipart transfer started");
        return (bell_ble_transfer_result_t){0};
    }
    if (control_is(control, control_length, "@END")) {
        bell_ble_rx_state_t previous = transfer->rx_state;
        size_t received = transfer->rx_length;
        reset_rx(transfer);
        if (previous != BELL_BLE_RX_ASSEMBLING) {
            return text_frame("@ERROR:NO_RX_TRANSFER");
        }
        if (received == 0) {
            return text_frame("@ERROR:EMPTY_JSON");
        }
        ESP_LOGI(RX_TAG, "Multipart request complete: %zu bytes", received);
        return (bell_ble_transfer_result_t){BELL_BLE_TRANSFER_COMMAND, transfer->request, received};
    }
    if (transfer->rx_state == BELL_BLE_RX_ASSEMBLING) {
        if (length > sizeof(transfer->request) - transfer->rx_length) {
            transfer->rx_state = BELL_BLE_RX_DISCARDING;
            transfer->rx_length = 0;
            transfer->rx_activity_ms = now_ms;
            ESP_LOGW(RX_TAG, "Maximum payload exceeded");
            return text_frame("@ERROR:RX_TOO_LARGE");
        }
        memcpy(transfer->request + transfer->rx_length, bytes, length);
        transfer->rx_length += length;
        transfer->rx_activity_ms = now_ms;
        ESP_LOGD(RX_TAG, "Chunk received: %zu bytes, %zu total", length, transfer->rx_length);
        return (bell_ble_transfer_result_t){0};
    }
    if (transfer->rx_state == BELL_BLE_RX_DISCARDING) {
        return (bell_ble_transfer_result_t){0};
    }
    return (bell_ble_transfer_result_t){BELL_BLE_TRANSFER_COMMAND, bytes, length};
}

bell_ble_transfer_result_t bell_ble_transfer_reply(bell_ble_transfer_t *transfer, size_t length,
                                                  size_t tx_limit, int64_t now_ms)
{
    size_t limit = tx_limit < BELL_BLE_SHORT_TX_BYTES ? tx_limit : BELL_BLE_SHORT_TX_BYTES;
    reset_tx(transfer);
    if (length > BELL_BLE_MAX_RESPONSE_BYTES) {
        ESP_LOGW(TX_TAG, "Maximum response size exceeded");
        return text_frame(BELL_BLE_ERROR_TOO_LARGE);
    }
    if (length <= limit) {
        return (bell_ble_transfer_result_t){BELL_BLE_TRANSFER_FRAME, transfer->response, length};
    }

    int prefix = snprintf(transfer->frame, sizeof(transfer->frame), "@START:%zu", length);
    if (prefix < 0 || (size_t)prefix > limit) {
        return text_frame("@ERROR:MTU");
    }
    transfer->tx_length = length;
    transfer->tx_activity_ms = now_ms;
    ESP_LOGI(TX_TAG, "Multipart transfer started: %zu bytes", length);
    return (bell_ble_transfer_result_t){BELL_BLE_TRANSFER_FRAME, transfer->frame, (size_t)prefix};
}
