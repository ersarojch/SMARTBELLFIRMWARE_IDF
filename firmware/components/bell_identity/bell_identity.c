#include "bell_identity.h"

#include <stdatomic.h>
#include <stdint.h>
#include <string.h>

#include "bell_config.h"
#include "bell_utf8.h"
#include "esp_log.h"
#include "esp_mac.h"

enum {
    FACTORY_MAC_BYTES = 6,
    BLE_SUFFIX_MAC_BYTES = 3,
    ID_PREFIX_MAX_BYTES = 12,
    BLE_PREFIX_MAX_BYTES = BELL_BLE_NAME_MAX_BYTES - 1 - BLE_SUFFIX_MAC_BYTES * 2,
    DEVICE_ID_CAPACITY = ID_PREFIX_MAX_BYTES + 1 + FACTORY_MAC_BYTES * 2 + 1,
};

_Static_assert(sizeof(CONFIG_SMARTBELL_DEVICE_ID_PREFIX) > 1 &&
               sizeof(CONFIG_SMARTBELL_DEVICE_ID_PREFIX) - 1 <= ID_PREFIX_MAX_BYTES &&
               __builtin_strspn(CONFIG_SMARTBELL_DEVICE_ID_PREFIX, "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") ==
               sizeof(CONFIG_SMARTBELL_DEVICE_ID_PREFIX) - 1,
               "Device ID prefix must be 1 to 12 uppercase ASCII letters or digits");
#ifdef CONFIG_SMARTBELL_BLE_AUTO_NAMING
_Static_assert(sizeof(CONFIG_SMARTBELL_BLE_NAME_PREFIX) > 1 &&
               sizeof(CONFIG_SMARTBELL_BLE_NAME_PREFIX) - 1 <= BLE_PREFIX_MAX_BYTES,
               "BLE name prefix must be 1 to 22 bytes to fit the complete name in the scan response");
#else
_Static_assert(sizeof(CONFIG_SMARTBELL_BLE_LEGACY_NAME) > 1 &&
               sizeof(CONFIG_SMARTBELL_BLE_LEGACY_NAME) - 1 <= BELL_BLE_NAME_MAX_BYTES,
               "Legacy BLE name must be 1 to 29 bytes to fit the scan response");
#endif

static const char *const TAG = "IDENTITY";
static atomic_bool ready;
static char device_id[DEVICE_ID_CAPACITY];
static char ble_name[BELL_BLE_NAME_MAX_BYTES + 1];

static bool is_printable_label(const char *text, size_t length)
{
    size_t pos = 0;
    bool nonblank = false;
    while (pos < length) {
        unsigned char first = text[pos];
        if (first >= 0x80) {
            size_t count = bell_utf8_sequence_length(&text[pos], length - pos);
            if (count == 0 || (first == 0xc2 && (unsigned char)text[pos + 1] <= 0x9f)) {
                return false;
            }
            nonblank = true;
            pos += count;
        } else {
            if (first < ' ' || first == 0x7f) {
                return false;
            }
            nonblank |= first != ' ';
            ++pos;
        }
    }
    return nonblank;
}

/* mac_count zero selects a literal label. Otherwise append the requested MAC bytes in hex. */
static esp_err_t format_label(const char *label, const uint8_t *mac, size_t mac_count, char *out, size_t capacity)
{
    static const char hex[] = "0123456789ABCDEF";
    if (label == NULL || out == NULL || mac_count > FACTORY_MAC_BYTES || (mac_count != 0 && mac == NULL)) {
        return ESP_ERR_INVALID_ARG;
    }
    size_t suffix_length = mac_count == 0 ? 0 : 1 + 2 * mac_count;
    if (capacity <= suffix_length) {
        return ESP_ERR_INVALID_SIZE;
    }
    size_t label_limit = capacity - suffix_length - 1;
    size_t length = 0;
    while (length <= label_limit && label[length] != '\0') {
        ++length;
    }
    if (length > label_limit) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (!is_printable_label(label, length)) {
        return ESP_ERR_INVALID_ARG;
    }

    memcpy(out, label, length);
    if (mac_count != 0) {
        out[length++] = '-';
        for (size_t i = 0; i < mac_count; ++i) {
            out[length++] = hex[mac[i] >> 4];
            out[length++] = hex[mac[i] & 0xf];
        }
    }
    out[length] = '\0';
    return ESP_OK;
}

esp_err_t bell_identity_init(void)
{
    if (bell_identity_is_ready()) {
        return ESP_OK;
    }
    uint8_t mac[FACTORY_MAC_BYTES];
    esp_err_t error = esp_efuse_mac_get_default(mac);
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "Factory MAC read failed (%s)", esp_err_to_name(error));
        return error;
    }
    const uint8_t zero_mac[FACTORY_MAC_BYTES] = {0};
    if ((mac[0] & 1) != 0 || memcmp(mac, zero_mac, sizeof(mac)) == 0) {
        ESP_LOGE(TAG, "Factory MAC is zero or multicast");
        return ESP_ERR_INVALID_MAC;
    }

    error = format_label(CONFIG_SMARTBELL_DEVICE_ID_PREFIX, mac, sizeof(mac), device_id, sizeof(device_id));
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "Device ID prefix is invalid (%s)", esp_err_to_name(error));
        return error;
    }
#ifdef CONFIG_SMARTBELL_BLE_AUTO_NAMING
    error = format_label(CONFIG_SMARTBELL_BLE_NAME_PREFIX, mac + sizeof(mac) - BLE_SUFFIX_MAC_BYTES,
                         BLE_SUFFIX_MAC_BYTES, ble_name, sizeof(ble_name));
#else
    error = format_label(CONFIG_SMARTBELL_BLE_LEGACY_NAME, NULL, 0, ble_name, sizeof(ble_name));
#endif
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "BLE name configuration is invalid (%s)", esp_err_to_name(error));
        return error;
    }
    atomic_store(&ready, true);
    return ESP_OK;
}

bool bell_identity_is_ready(void)
{
    return atomic_load(&ready);
}

const char *bell_identity_get_device_id(void)
{
    return bell_identity_is_ready() ? device_id : NULL;
}

const char *bell_identity_get_ble_name(void)
{
    return bell_identity_is_ready() ? ble_name : NULL;
}
