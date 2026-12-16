#pragma once

#include <stdint.h>
#include <string.h>

#include "bell_config.h"
#include "esp_gap_ble_api.h"

enum { BELL_BLE_PRIMARY_ADV_BYTES = 3 + BELL_BLE_AD_HEADER_BYTES + ESP_UUID_LEN_128 };

typedef struct {
    uint8_t primary[BELL_BLE_PRIMARY_ADV_BYTES];
    uint8_t scan_response[BELL_BLE_ADV_PACKET_BYTES];
    size_t scan_response_length;
} bell_ble_advertising_t;

_Static_assert(BELL_BLE_ADV_PACKET_BYTES == ESP_BLE_ADV_DATA_LEN_MAX &&
               BELL_BLE_ADV_PACKET_BYTES == ESP_BLE_SCAN_RSP_DATA_LEN_MAX,
               "SmartBell uses legacy advertising and scan response packets");

static inline esp_err_t bell_ble_build_advertising(const uint8_t service_uuid[ESP_UUID_LEN_128],
                                                   const char *name, bell_ble_advertising_t *packets)
{
    if (service_uuid == NULL || name == NULL || packets == NULL || name[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    size_t name_length = 0;
    while (name_length <= BELL_BLE_NAME_MAX_BYTES && name[name_length] != '\0') {
        ++name_length;
    }
    if (name_length > BELL_BLE_NAME_MAX_BYTES) {
        return ESP_ERR_INVALID_SIZE;
    }

    const uint8_t header[] = {
        2, ESP_BLE_AD_TYPE_FLAG, ESP_BLE_ADV_FLAG_GEN_DISC | ESP_BLE_ADV_FLAG_BREDR_NOT_SPT,
        ESP_UUID_LEN_128 + 1, ESP_BLE_AD_TYPE_128SRV_CMPL,
    };
    memcpy(packets->primary, header, sizeof(header));
    memcpy(packets->primary + sizeof(header), service_uuid, ESP_UUID_LEN_128);

    packets->scan_response[0] = (uint8_t)(name_length + 1);
    packets->scan_response[1] = ESP_BLE_AD_TYPE_NAME_CMPL;
    memcpy(packets->scan_response + BELL_BLE_AD_HEADER_BYTES, name, name_length);
    size_t length = BELL_BLE_AD_HEADER_BYTES + name_length;

    // Preserve the original 40–80 ms preference when the complete name leaves room.
    const uint8_t connection_interval[] = {5, ESP_BLE_AD_TYPE_INT_RANGE, 0x20, 0, 0x40, 0};
    if (sizeof(packets->scan_response) - length >= sizeof(connection_interval)) {
        memcpy(packets->scan_response + length, connection_interval, sizeof(connection_interval));
        length += sizeof(connection_interval);
    }
    packets->scan_response_length = length;
    return ESP_OK;
}
