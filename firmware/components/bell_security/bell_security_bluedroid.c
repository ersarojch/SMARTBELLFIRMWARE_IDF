#include "sdkconfig.h"

#ifdef CONFIG_BT_BLUEDROID_ENABLED

#include <stdlib.h>
#include <string.h>

#include "bell_security.h"
#include "esp_bt_main.h"
#include "esp_gap_ble_api.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

enum { BOND_REMOVAL_TIMEOUT_MS = 5000 };

typedef struct {
    esp_bd_addr_t address;
    esp_bt_status_t status;
} bond_removal_t;

static const char *const TAG = "SECURITY";
static StaticQueue_t removal_queue_control;
static uint8_t removal_queue_storage[sizeof(bond_removal_t)];
static QueueHandle_t removal_queue;

static void bond_removal_callback(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t *param)
{
    if (event == ESP_GAP_BLE_REMOVE_BOND_DEV_COMPLETE_EVT) {
        bond_removal_t result = {.status = param->remove_bond_dev_cmpl.status};
        memcpy(result.address, param->remove_bond_dev_cmpl.bd_addr, sizeof(result.address));
        xQueueSend(removal_queue, &result, 0);
    }
}

static esp_err_t remove_bond(esp_bd_addr_t address, TickType_t started)
{
    const TickType_t timeout = pdMS_TO_TICKS(BOND_REMOVAL_TIMEOUT_MS);
    esp_err_t error = esp_ble_remove_bond_device(address);
    if (error != ESP_OK) {
        return error;
    }
    for (;;) {
        TickType_t elapsed = xTaskGetTickCount() - started;
        bond_removal_t result;
        if (elapsed >= timeout || xQueueReceive(removal_queue, &result, timeout - elapsed) != pdTRUE) {
            return ESP_ERR_TIMEOUT;
        }
        if (memcmp(address, result.address, sizeof(result.address)) == 0) {
            if (result.status == ESP_BT_STATUS_SUCCESS) {
                return ESP_OK;
            }
            ESP_LOGE(TAG, "Bond removal failed (GAP status %d)", result.status);
            return ESP_FAIL;
        }
    }
}

static esp_err_t verify_reloaded_bonds(void)
{
    // The SDK flushes its configuration but does not propagate the NVS write status
    // through the completion event. Reload it before allowing pending to be cleared.
    esp_err_t error = esp_bluedroid_disable();
    if (error == ESP_OK) {
        error = esp_bluedroid_deinit();
    }
    if (error == ESP_OK) {
        error = esp_bluedroid_init();
    }
    if (error == ESP_OK) {
        error = esp_bluedroid_enable();
    }
    if (error == ESP_OK && esp_ble_get_bond_device_num() != 0) {
        ESP_LOGE(TAG, "Bond table could not be verified empty after reload");
        return ESP_ERR_INVALID_STATE;
    }
    return error;
}

esp_err_t bell_security_revoke_bluedroid_bonds(void)
{
    int count = esp_ble_get_bond_device_num();
    if (count < 0 || count > CONFIG_BT_SMP_MAX_BONDS) {
        return ESP_ERR_INVALID_STATE;
    }
    if (count == 0) {
        return ESP_OK;  // The host just loaded the bond table from flash.
    }

    removal_queue = xQueueCreateStatic(1, sizeof(bond_removal_t), removal_queue_storage, &removal_queue_control);
    if (removal_queue == NULL) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t error = esp_ble_gap_register_callback(bond_removal_callback);
    if (error != ESP_OK) {
        return error;
    }

    size_t bytes = (size_t)count * sizeof(esp_ble_bond_dev_t);
    esp_ble_bond_dev_t *devices = calloc(1, bytes);
    if (devices == NULL) {
        return ESP_ERR_NO_MEM;
    }
    int listed = count;
    error = esp_ble_get_bond_device_list(&listed, devices);
    if (error == ESP_OK && listed != count) {
        error = ESP_ERR_INVALID_STATE;
    }
    TickType_t started = xTaskGetTickCount();
    for (int i = 0; error == ESP_OK && i < count; ++i) {
        error = remove_bond(devices[i].bd_addr, started);
    }
    // The IDF list includes key material even though only the addresses are needed.
    volatile uint8_t *sensitive = (volatile uint8_t *)devices;
    for (size_t i = 0; i < bytes; ++i) {
        sensitive[i] = 0;
    }
    free(devices);

    if (error != ESP_OK) {
        return error;
    }
    if (esp_ble_get_bond_device_num() != 0) {
        return ESP_ERR_INVALID_STATE;
    }
    return verify_reloaded_bonds();
}

bool bell_security_accepts_auth_mode(uint8_t mode)
{
    return (mode & ESP_LE_AUTH_REQ_SC_MITM_BOND) == ESP_LE_AUTH_REQ_SC_MITM_BOND;
}

esp_err_t bell_security_configure_bluedroid(void)
{
    uint32_t passkey;
    esp_err_t error = bell_security_get_passkey(&passkey);
    if (error != ESP_OK) {
        return error;
    }
    uint8_t auth = ESP_LE_AUTH_REQ_SC_MITM_BOND;
    uint8_t io = ESP_IO_CAP_OUT;
    uint8_t key_size = 16;
    uint8_t strict = ESP_BLE_ONLY_ACCEPT_SPECIFIED_AUTH_ENABLE;
    uint8_t no_oob = ESP_BLE_OOB_DISABLE;
    uint8_t key_distribution = ESP_BLE_ENC_KEY_MASK | ESP_BLE_ID_KEY_MASK;
    const struct {
        esp_ble_sm_param_t parameter;
        void *value;
        uint8_t length;
    } settings[] = {
        {ESP_BLE_SM_SET_STATIC_PASSKEY, &passkey, sizeof(passkey)},
        {ESP_BLE_SM_AUTHEN_REQ_MODE, &auth, sizeof(auth)},
        {ESP_BLE_SM_IOCAP_MODE, &io, sizeof(io)},
        {ESP_BLE_SM_MAX_KEY_SIZE, &key_size, sizeof(key_size)},
        {ESP_BLE_SM_MIN_KEY_SIZE, &key_size, sizeof(key_size)},
        {ESP_BLE_SM_ONLY_ACCEPT_SPECIFIED_SEC_AUTH, &strict, sizeof(strict)},
        {ESP_BLE_SM_OOB_SUPPORT, &no_oob, sizeof(no_oob)},
        {ESP_BLE_SM_SET_INIT_KEY, &key_distribution, sizeof(key_distribution)},
        {ESP_BLE_SM_SET_RSP_KEY, &key_distribution, sizeof(key_distribution)},
    };
    for (size_t i = 0; i < sizeof(settings) / sizeof(settings[0]); ++i) {
        error = esp_ble_gap_set_security_param(settings[i].parameter, settings[i].value, settings[i].length);
        if (error != ESP_OK) {
            return error;
        }
    }
    return ESP_OK;
}

#endif
