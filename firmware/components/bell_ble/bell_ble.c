#include "bell_ble.h"
#include "sdkconfig.h"

#ifdef CONFIG_BT_BLUEDROID_ENABLED

#include <inttypes.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "bell_ble_advertising.h"
#include "bell_ble_transfer.h"
#include "bell_commands.h"
#include "bell_config.h"
#include "bell_identity.h"
#include "bell_security.h"
#include "esp_bt.h"
#include "esp_bt_main.h"
#include "esp_gap_ble_api.h"
#include "esp_gatt_common_api.h"
#include "esp_gatts_api.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

enum {
    SERVICE, STATUS_DECL, STATUS_VALUE, RX_DECL, RX_VALUE, TX_DECL, TX_VALUE, TX_CCCD, ATTR_COUNT,
    APP_ID = 0,
    ATT_DEFAULT_MTU = 23,
    ATT_HEADER_BYTES = 3,
    READY_SERVICE = 1, READY_ADV = 2, READY_SCAN = 4,
    READY_PACKETS = READY_ADV | READY_SCAN,
    READY_ALL = READY_SERVICE | READY_PACKETS,
    WORKER_PRIORITY = 4,
    WORKER_POLL_MS = 25,
    NOTIFY_TIMEOUT_US = 1000000,
    SECURE_READ = ESP_GATT_PERM_READ_ENC_MITM | ESP_GATT_PERM_ENCRYPT_KEY_SIZE(16),
    SECURE_WRITE = ESP_GATT_PERM_WRITE_ENC_MITM | ESP_GATT_PERM_ENCRYPT_KEY_SIZE(16),
};

static const char *const TAG = "BLE";
static const char status_text[] = "SmartBell V1.8 Secure";
static const char ready_text[] = "{\"status\":\"ready\"}";
static const uint16_t primary_uuid = ESP_GATT_UUID_PRI_SERVICE;
static const uint16_t declaration_uuid = ESP_GATT_UUID_CHAR_DECLARE;
static const uint16_t cccd_uuid = ESP_GATT_UUID_CHAR_CLIENT_CONFIG;
static const uint8_t status_properties = ESP_GATT_CHAR_PROP_BIT_READ;
static const uint8_t rx_properties = ESP_GATT_CHAR_PROP_BIT_WRITE;
static const uint8_t tx_properties = ESP_GATT_CHAR_PROP_BIT_READ | ESP_GATT_CHAR_PROP_BIT_NOTIFY;
static const uint8_t service_uuid[] = {0x01, 0x00, 0xbd, 0x09, 0x4e, 0x7a, 0x27, 0x92,
                                       0x1f, 0x4c, 0xaa, 0x7c, 0x00, 0xd0, 0xa5, 0x28};
static const uint8_t status_uuid[] = {0x02, 0x00, 0xbd, 0x09, 0x4e, 0x7a, 0x27, 0x92,
                                      0x1f, 0x4c, 0xaa, 0x7c, 0x00, 0xd0, 0xa5, 0x28};
static const uint8_t rx_uuid[] = {0x03, 0x00, 0xbd, 0x09, 0x4e, 0x7a, 0x27, 0x92,
                                  0x1f, 0x4c, 0xaa, 0x7c, 0x00, 0xd0, 0xa5, 0x28};
static const uint8_t tx_uuid[] = {0x04, 0x00, 0xbd, 0x09, 0x4e, 0x7a, 0x27, 0x92,
                                  0x1f, 0x4c, 0xaa, 0x7c, 0x00, 0xd0, 0xa5, 0x28};

static const esp_gatts_attr_db_t attributes[ATTR_COUNT] = {
    [SERVICE] = {{ESP_GATT_AUTO_RSP}, {ESP_UUID_LEN_16, (uint8_t *)&primary_uuid, ESP_GATT_PERM_READ,
                                      sizeof(service_uuid), sizeof(service_uuid), (uint8_t *)service_uuid}},
    [STATUS_DECL] = {{ESP_GATT_AUTO_RSP}, {ESP_UUID_LEN_16, (uint8_t *)&declaration_uuid, ESP_GATT_PERM_READ,
                                          1, 1, (uint8_t *)&status_properties}},
    [STATUS_VALUE] = {{ESP_GATT_AUTO_RSP}, {ESP_UUID_LEN_128, (uint8_t *)status_uuid, ESP_GATT_PERM_READ,
                                           sizeof(status_text) - 1, sizeof(status_text) - 1, (uint8_t *)status_text}},
    [RX_DECL] = {{ESP_GATT_AUTO_RSP}, {ESP_UUID_LEN_16, (uint8_t *)&declaration_uuid, ESP_GATT_PERM_READ,
                                      1, 1, (uint8_t *)&rx_properties}},
    [RX_VALUE] = {{ESP_GATT_RSP_BY_APP}, {ESP_UUID_LEN_128, (uint8_t *)rx_uuid, SECURE_WRITE,
                                          BELL_BLE_SHORT_RX_BYTES, 0, NULL}},
    [TX_DECL] = {{ESP_GATT_AUTO_RSP}, {ESP_UUID_LEN_16, (uint8_t *)&declaration_uuid, ESP_GATT_PERM_READ,
                                      1, 1, (uint8_t *)&tx_properties}},
    [TX_VALUE] = {{ESP_GATT_RSP_BY_APP}, {ESP_UUID_LEN_128, (uint8_t *)tx_uuid, SECURE_READ,
                                          BELL_BLE_SHORT_TX_BYTES, 0, NULL}},
    [TX_CCCD] = {{ESP_GATT_RSP_BY_APP}, {ESP_UUID_LEN_16, (uint8_t *)&cccd_uuid, SECURE_READ | SECURE_WRITE,
                                        2, 0, NULL}},
};

static esp_ble_adv_params_t adv_parameters = {.adv_int_min = BELL_BLE_ADV_INTERVAL_MIN,
    .adv_int_max = BELL_BLE_ADV_INTERVAL_MAX,
    .adv_type = ADV_TYPE_IND, .own_addr_type = BLE_ADDR_TYPE_PUBLIC, .peer_addr_type = BLE_ADDR_TYPE_PUBLIC,
    .channel_map = ADV_CHNL_ALL, .adv_filter_policy = ADV_FILTER_ALLOW_SCAN_ANY_CON_ANY};

typedef enum { ADV_IDLE, ADV_STARTING, ADV_ACTIVE, ADV_STOPPING } adv_phase_t;

typedef struct {
    uint32_t generation;
    uint32_t subscription_generation;
    uint32_t sequence;
    uint16_t length;
    char bytes[BELL_BLE_SHORT_RX_BYTES];
} rx_item_t;

typedef struct {
    bool connected;
    bool closing;
    bool disconnect_requested;
    bool pairing_checked;
    bool pairing_allowed;
    bool security_request_pending;
    bool encrypted;
    bool authenticated;
    bool bonded;
    bool subscribed;
    bool congested;
    bool notify_pending;
    bool notify_suspended;
    uint16_t conn_id;
    uint16_t mtu;
    uint32_t subscription_generation;
    uint32_t rx_sequence;
    esp_bd_addr_t peer;
    int64_t notify_deadline;
    uint16_t tx_length;
    uint8_t tx_value[BELL_BLE_SHORT_TX_BYTES];
} ble_session_t;

// The BTC callbacks and command worker share only short state snapshots under this lock.
// Bluetooth API calls, the JSON processor and logging run outside the critical section.
static portMUX_TYPE state_lock = portMUX_INITIALIZER_UNLOCKED;
static ble_session_t session;
static uint32_t generation;
static bool attempted;
static bool initialized;
static bool start_requested;
static bool setup_failed;
static uint8_t ready_flags;
static adv_phase_t adv_phase;
static int64_t advertise_after;
static esp_gatt_if_t server_if = ESP_GATT_IF_NONE;
static uint16_t handles[ATTR_COUNT];
static QueueHandle_t rx_queue;
static StaticQueue_t queue_buffer;
static uint8_t queue_data[BELL_BLE_QUEUE_DEPTH * sizeof(rx_item_t)];
static StaticTask_t worker_task;
static StackType_t worker_stack[BELL_BLE_WORKER_STACK_BYTES / sizeof(StackType_t)];
static bell_ble_transfer_t transfer;

static bool authorized_locked(void)
{
    return start_requested && !setup_failed && session.connected && !session.closing &&
           session.encrypted && session.authenticated && session.bonded;
}

static bool current_write_locked(const rx_item_t *item)
{
    return item->generation == generation && item->subscription_generation == session.subscription_generation &&
           authorized_locked();
}

static bool is_peer_locked(uint16_t conn_id, const uint8_t *peer)
{
    return session.connected && session.conn_id == conn_id && memcmp(session.peer, peer, ESP_BD_ADDR_LEN) == 0;
}

static uint16_t notification_limit_locked(void)
{
    uint16_t payload = session.mtu - ATT_HEADER_BYTES;
    return payload < BELL_BLE_SHORT_TX_BYTES ? payload : BELL_BLE_SHORT_TX_BYTES;
}

static void setup_failure(const char *step, int error)
{
    portENTER_CRITICAL(&state_lock);
    setup_failed = true;
    portEXIT_CRITICAL(&state_lock);
    ESP_LOGE(TAG, "%s failed (%d); BLE service unavailable", step, error);
}

static void mark_ready(uint8_t flag)
{
    portENTER_CRITICAL(&state_lock);
    bool packets_were_ready = (ready_flags & READY_PACKETS) == READY_PACKETS;
    ready_flags |= flag;
    bool packets_completed = !setup_failed && !packets_were_ready && (ready_flags & READY_PACKETS) == READY_PACKETS;
    portEXIT_CRITICAL(&state_lock);
    if (packets_completed) {
        ESP_LOGI(TAG, "Advertising configuration complete");
    }
}

static void gap_callback(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t *param)
{
    switch (event) {
    case ESP_GAP_BLE_ADV_DATA_RAW_SET_COMPLETE_EVT:
        if (param->adv_data_raw_cmpl.status == ESP_BT_STATUS_SUCCESS) {
            mark_ready(READY_ADV);
        } else {
            setup_failure("Advertising data", param->adv_data_raw_cmpl.status);
        }
        break;
    case ESP_GAP_BLE_SCAN_RSP_DATA_RAW_SET_COMPLETE_EVT:
        if (param->scan_rsp_data_raw_cmpl.status == ESP_BT_STATUS_SUCCESS) {
            mark_ready(READY_SCAN);
        } else {
            setup_failure("Scan response data", param->scan_rsp_data_raw_cmpl.status);
        }
        break;
    case ESP_GAP_BLE_ADV_START_COMPLETE_EVT:
        if (param->adv_start_cmpl.status == ESP_BT_STATUS_SUCCESS) {
            portENTER_CRITICAL(&state_lock);
            if (adv_phase == ADV_STARTING) {
                adv_phase = ADV_ACTIVE;
            }
            portEXIT_CRITICAL(&state_lock);
            ESP_LOGI(TAG, "Advertising started");
        } else {
            setup_failure("Advertising start", param->adv_start_cmpl.status);
        }
        break;
    case ESP_GAP_BLE_ADV_STOP_COMPLETE_EVT:
        portENTER_CRITICAL(&state_lock);
        if (adv_phase == ADV_STOPPING) {
            adv_phase = ADV_IDLE;
        }
        portEXIT_CRITICAL(&state_lock);
        if (param->adv_stop_cmpl.status != ESP_BT_STATUS_SUCCESS) {
            setup_failure("Advertising stop", param->adv_stop_cmpl.status);
        }
        break;
    case ESP_GAP_BLE_SEC_REQ_EVT: {
        const uint8_t *peer = param->ble_security.ble_req.bd_addr;
        portENTER_CRITICAL(&state_lock);
        bool current = start_requested && !setup_failed && bell_security_is_ready() &&
                       session.connected && !session.closing &&
                       memcmp(session.peer, peer, ESP_BD_ADDR_LEN) == 0;
        bool defer = current && !session.pairing_checked;
        bool accept = current && session.pairing_allowed;
        if (defer) {
            session.security_request_pending = true;
        }
        portEXIT_CRITICAL(&state_lock);
        if (!defer) {
            esp_ble_gap_security_rsp(param->ble_security.ble_req.bd_addr, accept);
        }
        break;
    }
    case ESP_GAP_BLE_AUTH_CMPL_EVT: {
        const esp_ble_auth_cmpl_t *auth = &param->ble_security.auth_cmpl;
        bool accepted = auth->success && bell_security_accepts_auth_mode(auth->auth_mode);
        portENTER_CRITICAL(&state_lock);
        bool current = start_requested && !setup_failed && bell_security_is_ready() &&
                       session.connected && session.pairing_allowed &&
                       !session.closing && memcmp(session.peer, auth->bd_addr, ESP_BD_ADDR_LEN) == 0;
        if (current) {
            session.encrypted = accepted;
            session.authenticated = accepted;
            session.bonded = accepted;
            session.closing = !accepted;
        }
        portEXIT_CRITICAL(&state_lock);
        if (current && accepted) {
            ESP_LOGI("SECURITY", "Authenticated encrypted BLE link established");
        } else if (current && auth->success) {
            ESP_LOGW("SECURITY", "Authentication mode refused (mode 0x%02X)", (unsigned)auth->auth_mode);
        } else if (current) {
            ESP_LOGW("SECURITY", "Authentication failed (reason 0x%02X)", (unsigned)auth->fail_reason);
        }
        break;
    }
    case ESP_GAP_BLE_PASSKEY_REQ_EVT:
        esp_ble_passkey_reply(param->ble_security.ble_req.bd_addr, false, 0);
        break;
    case ESP_GAP_BLE_NC_REQ_EVT:
        esp_ble_confirm_reply(param->ble_security.key_notif.bd_addr, false);
        break;
    default:
        // A display-only static passkey needs no PASSKEY_NOTIF log or reply.
        break;
    }
}

static void connected(const esp_ble_gatts_cb_param_t *param, esp_gatt_if_t gatts_if)
{
    portENTER_CRITICAL(&state_lock);
    bool ready = start_requested && !setup_failed && ready_flags == READY_ALL;
    bool busy = session.connected;
    bool accept = ready && !busy && bell_security_is_ready();
    if (accept) {
        adv_phase = ADV_IDLE; // Connectable advertising ends on connection.
        ++generation;
        session = (ble_session_t){.connected = true, .conn_id = param->connect.conn_id, .mtu = ATT_DEFAULT_MTU};
        memcpy(session.peer, param->connect.remote_bda, ESP_BD_ADDR_LEN);
    } else if (!busy) {
        adv_phase = ADV_IDLE;
    }
    portEXIT_CRITICAL(&state_lock);
    if (accept) {
        ESP_LOGI(TAG, "Device connected; awaiting authentication");
    } else {
        esp_ble_gatts_close(gatts_if, param->connect.conn_id);
        ESP_LOGW(TAG, "Connection refused (%s)", !ready ? "GATT service unavailable" :
                 busy ? "another phone is connected" : "PIN configuration unavailable");
    }
}

static void disconnected(const esp_ble_gatts_cb_param_t *param)
{
    int64_t next_adv = esp_timer_get_time() + BELL_BLE_RESTART_ADV_MS * 1000;
    portENTER_CRITICAL(&state_lock);
    bool current = is_peer_locked(param->disconnect.conn_id, param->disconnect.remote_bda);
    if (current) {
        ++generation;
        session = (ble_session_t){0};
        advertise_after = next_adv;
    }
    portEXIT_CRITICAL(&state_lock);
    if (current) {
        xQueueReset(rx_queue);
        ESP_LOGI(TAG, "Device disconnected (reason 0x%02X)", (unsigned)param->disconnect.reason);
    }
}

static void read_attribute(esp_gatt_if_t gatts_if, const esp_ble_gatts_cb_param_t *param)
{
    esp_gatt_rsp_t reply = {0};
    esp_gatt_status_t status = ESP_GATT_INSUF_AUTHENTICATION;
    uint8_t cccd[2] = {0};
    portENTER_CRITICAL(&state_lock);
    if (authorized_locked() && is_peer_locked(param->read.conn_id, param->read.bda)) {
        const uint8_t *value;
        uint16_t length;
        if (param->read.handle == handles[TX_CCCD]) {
            cccd[0] = session.subscribed;
            value = cccd;
            length = sizeof(cccd);
        } else {
            value = session.tx_length > 0 ? session.tx_value : (const uint8_t *)ready_text;
            length = session.tx_length > 0 ? session.tx_length : sizeof(ready_text) - 1;
        }
        if (param->read.offset > length) {
            status = ESP_GATT_INVALID_OFFSET;
        } else {
            reply.attr_value.handle = param->read.handle;
            reply.attr_value.offset = param->read.offset;
            reply.attr_value.len = length - param->read.offset;
            memcpy(reply.attr_value.value, value + param->read.offset, reply.attr_value.len);
            status = ESP_GATT_OK;
        }
    }
    portEXIT_CRITICAL(&state_lock);
    if (param->read.need_rsp && esp_ble_gatts_send_response(gatts_if, param->read.conn_id, param->read.trans_id,
                                                            status, status == ESP_GATT_OK ? &reply : NULL) != ESP_OK) {
        ESP_LOGW(TAG, "TX read response failed");
    }
}

static void write_attribute(esp_gatt_if_t gatts_if, const esp_ble_gatts_cb_param_t *param)
{
    if (!param->write.need_rsp) {
        return; // The reference RX characteristic requires a write with response.
    }
    bool cccd = param->write.handle == handles[TX_CCCD];
    portENTER_CRITICAL(&state_lock);
    bool authorized = authorized_locked() && is_peer_locked(param->write.conn_id, param->write.bda);
    uint32_t owner = generation;
    uint32_t subscription = session.subscription_generation;
    uint16_t mtu = session.mtu;
    // Include rejected RX attempts so a later @END cannot commit an assembly missing a write.
    uint32_t sequence = authorized && !cccd ? ++session.rx_sequence : 0;
    portEXIT_CRITICAL(&state_lock);

    esp_gatt_status_t status = ESP_GATT_OK;
    if (!authorized) {
        status = ESP_GATT_INSUF_AUTHENTICATION;
    } else if (param->write.is_prep) {
        status = ESP_GATT_REQ_NOT_SUPPORTED;
    } else if (param->write.offset != 0) {
        status = ESP_GATT_INVALID_OFFSET;
    } else if (cccd) {
        if (param->write.len != 2 || param->write.value[0] > 1 || param->write.value[1] != 0) {
            status = ESP_GATT_CCC_CFG_ERR;
        }
    } else if (!bell_security_is_ready() && !bell_security_restart_pending()) {
        status = ESP_GATT_BUSY;
    } else if (param->write.len == 0 || param->write.len > BELL_BLE_SHORT_RX_BYTES ||
               param->write.len > mtu - ATT_HEADER_BYTES) {
        status = ESP_GATT_INVALID_ATTR_LEN;
    } else if (uxQueueSpacesAvailable(rx_queue) == 0) {
        status = ESP_GATT_BUSY;
    }
    esp_err_t error = esp_ble_gatts_send_response(gatts_if, param->write.conn_id, param->write.trans_id, status, NULL);
    if (status != ESP_GATT_OK || error != ESP_OK) {
        if (!authorized) {
            ESP_LOGW("SECURITY", "Unauthorized GATT write rejected");
        } else if (error != ESP_OK || status == ESP_GATT_BUSY) {
            ESP_LOGW(TAG, "GATT write could not be accepted");
        }
        return;
    }
    if (cccd) {
        bool subscribed = param->write.value[0] == 1;
        portENTER_CRITICAL(&state_lock);
        if (owner == generation && authorized_locked()) {
            if (session.subscribed && !subscribed) {
                // Flutter closes its subscription after a command, including after a reply timeout.
                ++session.subscription_generation;
                session.rx_sequence = 0;
            }
            session.subscribed = subscribed;
        }
        portEXIT_CRITICAL(&state_lock);
        ESP_LOGI(TAG, "Notifications %s", subscribed ? "enabled" : "disabled");
    } else {
        rx_item_t item = {.generation = owner, .subscription_generation = subscription,
                          .sequence = sequence, .length = param->write.len};
        memcpy(item.bytes, param->write.value, item.length);
        // The BTC callback is the only producer. Enqueue after posting the ATT acknowledgment.
        if (xQueueSend(rx_queue, &item, 0) != pdTRUE) {
            ESP_LOGW(TAG, "Command queue unavailable");
        }
    }
}

static void gatts_callback(esp_gatts_cb_event_t event, esp_gatt_if_t gatts_if, esp_ble_gatts_cb_param_t *param)
{
    switch (event) {
    case ESP_GATTS_REG_EVT:
        if (param->reg.status != ESP_GATT_OK) {
            setup_failure("GATT registration", param->reg.status);
            break;
        }
        portENTER_CRITICAL(&state_lock);
        server_if = gatts_if;
        portEXIT_CRITICAL(&state_lock);
        if (esp_ble_gatts_create_attr_tab(attributes, gatts_if, ATTR_COUNT, 0) != ESP_OK) {
            setup_failure("GATT attribute creation request", ESP_FAIL);
        }
        break;
    case ESP_GATTS_CREAT_ATTR_TAB_EVT:
        if (param->add_attr_tab.status != ESP_GATT_OK || param->add_attr_tab.num_handle != ATTR_COUNT) {
            setup_failure("GATT attribute creation", param->add_attr_tab.status);
            break;
        }
        memcpy(handles, param->add_attr_tab.handles, sizeof(handles));
        if (esp_ble_gatts_start_service(handles[SERVICE]) != ESP_OK) {
            setup_failure("GATT service start request", ESP_FAIL);
        }
        break;
    case ESP_GATTS_START_EVT:
        if (param->start.status == ESP_GATT_OK) {
            mark_ready(READY_SERVICE);
            ESP_LOGI(TAG, "GATT service ready (RX handle %u, TX handle %u)",
                     (unsigned)handles[RX_VALUE], (unsigned)handles[TX_VALUE]);
        } else {
            setup_failure("GATT service start", param->start.status);
        }
        break;
    case ESP_GATTS_CONNECT_EVT:
        connected(param, gatts_if);
        break;
    case ESP_GATTS_DISCONNECT_EVT:
        disconnected(param);
        break;
    case ESP_GATTS_MTU_EVT:
        if (param->mtu.mtu >= ATT_DEFAULT_MTU) {
            portENTER_CRITICAL(&state_lock);
            if (session.connected && session.conn_id == param->mtu.conn_id) {
                session.mtu = param->mtu.mtu;
            }
            portEXIT_CRITICAL(&state_lock);
            ESP_LOGI(TAG, "MTU negotiated: %u", param->mtu.mtu);
        }
        break;
    case ESP_GATTS_READ_EVT:
        if (param->read.handle == handles[TX_VALUE] || param->read.handle == handles[TX_CCCD]) {
            read_attribute(gatts_if, param);
        }
        break;
    case ESP_GATTS_WRITE_EVT:
        if (param->write.handle == handles[RX_VALUE] || param->write.handle == handles[TX_CCCD]) {
            write_attribute(gatts_if, param);
        }
        break;
    case ESP_GATTS_EXEC_WRITE_EVT:
        esp_ble_gatts_send_response(gatts_if, param->exec_write.conn_id, param->exec_write.trans_id,
                                    ESP_GATT_REQ_NOT_SUPPORTED, NULL);
        break;
    case ESP_GATTS_CONGEST_EVT:
        portENTER_CRITICAL(&state_lock);
        if (session.connected && session.conn_id == param->congest.conn_id) {
            session.congested = param->congest.congested;
        }
        portEXIT_CRITICAL(&state_lock);
        break;
    case ESP_GATTS_CONF_EVT: {
        portENTER_CRITICAL(&state_lock);
        bool current = session.connected && session.conn_id == param->conf.conn_id &&
                       param->conf.handle == handles[TX_VALUE] && (session.notify_pending || session.notify_suspended);
        bool short_json = current && session.tx_value[0] == '{';
        if (current) {
            session.notify_pending = false;
            session.notify_suspended = false;
        }
        portEXIT_CRITICAL(&state_lock);
        if (current) {
            if (param->conf.status != ESP_GATT_OK) {
                ESP_LOGW(TAG, "Notification failed; response available via TX read");
            } else if (short_json) {
                ESP_LOGI(TAG, "Notification accepted by stack");
            } else {
                ESP_LOGD(TAG, "Notification accepted by stack");
            }
        }
        break;
    }
    default:
        break;
    }
}

static bool bond_slot_available(const uint8_t *peer)
{
    int count = esp_ble_get_bond_device_num();
    if (count < 0 || count > CONFIG_BT_SMP_MAX_BONDS) {
        return false;
    }
    if (count < CONFIG_BT_SMP_MAX_BONDS) {
        return true;
    }
    // Refuse new peers at capacity rather than letting Bluedroid evict an older bond.
    size_t bytes = (size_t)count * sizeof(esp_ble_bond_dev_t);
    esp_ble_bond_dev_t *devices = calloc(1, bytes);
    if (devices == NULL) {
        return false;
    }
    bool found = false;
    if (esp_ble_get_bond_device_list(&count, devices) == ESP_OK) {
        for (int i = 0; i < count; ++i) {
            if (memcmp(peer, devices[i].bd_addr, ESP_BD_ADDR_LEN) == 0) {
                found = true;
                break;
            }
        }
    }
    volatile uint8_t *sensitive = (volatile uint8_t *)devices;
    for (size_t i = 0; i < bytes; ++i) {
        sensitive[i] = 0;
    }
    free(devices);
    return found;
}

static void start_security(uint32_t owner, esp_bd_addr_t peer)
{
    bool allowed = bond_slot_available(peer);
    portENTER_CRITICAL(&state_lock);
    bool current = owner == generation && session.connected && !session.closing && start_requested && !setup_failed;
    bool peer_requested = session.security_request_pending;
    if (current) {
        session.pairing_checked = true;
        session.pairing_allowed = allowed;
        session.closing = !allowed;
    }
    portEXIT_CRITICAL(&state_lock);
    if (!current) {
        return;
    }
    esp_err_t error = ESP_OK;
    if (peer_requested) {
        error = esp_ble_gap_security_rsp(peer, allowed);
    } else if (allowed) {
        error = esp_ble_set_encryption(peer, ESP_BLE_SEC_ENCRYPT_MITM);
    }
    if (!allowed) {
        ESP_LOGW("SECURITY", "Peer admission refused; bond storage unavailable or full");
    } else if (error != ESP_OK) {
        ESP_LOGW("SECURITY", "Could not start authentication");
        portENTER_CRITICAL(&state_lock);
        if (owner == generation) {
            session.closing = true;
        }
        portEXIT_CRITICAL(&state_lock);
    }
}

static void maintain_radio(void)
{
    enum { NONE, START_ADV, STOP_ADV, PAIR, DISCONNECT } action = NONE;
    int64_t now = esp_timer_get_time();
    esp_bd_addr_t peer;
    uint32_t owner;
    portENTER_CRITICAL(&state_lock);
    owner = generation;
    bool run = start_requested && !setup_failed;
    bool accept_new_peer = run && bell_security_is_ready();
    if (session.connected) {
        memcpy(peer, session.peer, sizeof(peer));
        bool close = !run || session.closing || (!accept_new_peer && !authorized_locked());
        if (close && !session.disconnect_requested) {
            session.closing = true;
            session.disconnect_requested = true;
            action = DISCONNECT;
        } else if (accept_new_peer && !session.closing && !session.pairing_checked) {
            action = PAIR;
        }
    } else if (accept_new_peer && ready_flags == READY_ALL && adv_phase == ADV_IDLE && now >= advertise_after) {
        adv_phase = ADV_STARTING;
        action = START_ADV;
    } else if (!accept_new_peer && adv_phase == ADV_ACTIVE) {
        adv_phase = ADV_STOPPING;
        action = STOP_ADV;
    }
    portEXIT_CRITICAL(&state_lock);

    switch (action) {
    case PAIR:
        start_security(owner, peer);
        break;
    case DISCONNECT:
        if (esp_ble_gap_disconnect(peer) != ESP_OK) {
            ESP_LOGW(TAG, "Disconnect request failed; protected access revoked");
        }
        break;
    case START_ADV:
        if (esp_ble_gap_start_advertising(&adv_parameters) != ESP_OK) {
            setup_failure("Advertising start request", ESP_FAIL);
        }
        break;
    case STOP_ADV:
        if (esp_ble_gap_stop_advertising() != ESP_OK) {
            setup_failure("Advertising stop request", ESP_FAIL);
        }
        break;
    case NONE:
        break;
    }
}

static bool publish_response(const rx_item_t *item, const char *value, size_t length, bool cache)
{
    int64_t now = esp_timer_get_time();
    uint16_t conn_id = 0;
    esp_gatt_if_t gatts_if = ESP_GATT_IF_NONE;
    uint16_t handle = 0;
    bool notify = false;
    bool congested = false;
    portENTER_CRITICAL(&state_lock);
    bool current = current_write_locked(item);
    bool oversized = current && length > notification_limit_locked();
    if (current && !oversized) {
        if (cache) {
            memcpy(session.tx_value, value, length);
            session.tx_length = (uint16_t)length;
        }
        congested = session.subscribed && session.congested;
        notify = session.subscribed && !session.congested && !session.notify_suspended;
        if (notify) {
            session.notify_pending = true;
            session.notify_deadline = now + NOTIFY_TIMEOUT_US;
            conn_id = session.conn_id;
            gatts_if = server_if;
            handle = handles[TX_VALUE];
        }
    }
    portEXIT_CRITICAL(&state_lock);
    if (oversized) {
        ESP_LOGW(TAG, "Frame exceeds negotiated payload: %zu bytes", length);
    }
    if (congested) {
        ESP_LOGW(TAG, "Notification congested; response available via TX read");
    }
    // Only this worker starts advertising. If the connection disappears after this
    // snapshot, no new connection can reuse its ID before this submission finishes.
    if (notify && esp_ble_gatts_send_indicate(gatts_if, conn_id, handle, (uint16_t)length,
                                             (uint8_t *)value, false) != ESP_OK) {
        portENTER_CRITICAL(&state_lock);
        if (item->generation == generation) {
            session.notify_pending = false;
        }
        portEXIT_CRITICAL(&state_lock);
        ESP_LOGW(TAG, "Notification submission failed; response available via TX read");
    }
    return current && !oversized;
}

typedef struct {
    uint32_t generation;
    uint32_t subscription_generation;
    uint32_t rx_sequence;
} worker_session_t;

static void sync_worker_session(worker_session_t *worker_session, uint32_t owner, uint32_t subscription)
{
    if (owner == worker_session->generation && subscription == worker_session->subscription_generation) {
        return;
    }
    if (bell_ble_transfer_reset(&transfer)) {
        ESP_LOGI(TAG, "Transfer cleared after %s", owner == worker_session->generation ?
                 "notifications disabled" : "session ended");
    }
    *worker_session = (worker_session_t){.generation = owner, .subscription_generation = subscription};
}

static size_t tx_limit_for_write(const rx_item_t *item)
{
    portENTER_CRITICAL(&state_lock);
    size_t limit = current_write_locked(item) ? notification_limit_locked() : 0;
    portEXIT_CRITICAL(&state_lock);
    return limit;
}

static bell_ble_transfer_result_t process_command(const rx_item_t *item, const bell_ble_transfer_result_t *command)
{
    if (tx_limit_for_write(item) == 0) {
        return (bell_ble_transfer_result_t){0};
    }
    const bell_command_context_t context = {.transport = BELL_TRANSPORT_BLE, .authenticated = true,
                                            .pin_change_required = bell_security_pin_change_required()};
    size_t length = 0;
    esp_err_t error = bell_commands_process(command->bytes, command->length, &context,
                                            transfer.response, sizeof(transfer.response), &length);
    size_t limit = tx_limit_for_write(item);
    if (limit == 0) {
        return (bell_ble_transfer_result_t){0};
    }
    if (error == ESP_ERR_INVALID_SIZE) {
        static const char too_large[] = BELL_BLE_ERROR_TOO_LARGE;
        ESP_LOGW(TAG, "Cannot serialize response within the BLE limit");
        return (bell_ble_transfer_result_t){BELL_BLE_TRANSFER_FRAME, too_large, sizeof(too_large) - 1};
    }
    if (error != ESP_OK) {
        static const char failed[] = "@ERROR:INTERNAL";
        return (bell_ble_transfer_result_t){BELL_BLE_TRANSFER_FRAME, failed, sizeof(failed) - 1};
    }
    return bell_ble_transfer_reply(&transfer, length, limit, esp_timer_get_time() / 1000);
}

static void process_write(const rx_item_t *item, worker_session_t *worker_session)
{
    size_t limit = tx_limit_for_write(item);
    if (limit == 0) {
        return;
    }
    sync_worker_session(worker_session, item->generation, item->subscription_generation);
    int64_t now_ms = esp_timer_get_time() / 1000;
    bell_ble_transfer_expire(&transfer, now_ms);
    if (item->sequence != worker_session->rx_sequence + 1) {
        bell_ble_transfer_rx_lost(&transfer, now_ms);
    }
    worker_session->rx_sequence = item->sequence;

    bool restarting = bell_security_restart_pending();
    if (!restarting && !bell_security_is_ready()) {
        return;
    }
    bell_ble_transfer_result_t result =
        bell_ble_transfer_receive(&transfer, item->bytes, item->length, limit, now_ms, restarting);
    bool processed_command = result.action == BELL_BLE_TRANSFER_COMMAND;
    if (processed_command) {
        result = process_command(item, &result);
    }
    bool cached = false;
    if (result.action == BELL_BLE_TRANSFER_NOTIFY_ONLY) {
        publish_response(item, result.bytes, result.length, false);
    } else if (result.action == BELL_BLE_TRANSFER_FRAME || result.action == BELL_BLE_TRANSFER_DONE) {
        cached = publish_response(item, result.bytes, result.length, true);
#ifdef CONFIG_SMARTBELL_TASK_STACK_DIAGNOSTICS
        if (cached && result.action == BELL_BLE_TRANSFER_DONE) {
            ESP_LOGI("BLE_TX", "Transfer completed; heap %" PRIu32 " bytes, minimum %" PRIu32
                     " bytes, worker stack minimum %u bytes",
                     esp_get_free_heap_size(), esp_get_minimum_free_heap_size(),
                     (unsigned)uxTaskGetStackHighWaterMark(NULL));
        }
#endif
    }
    if (processed_command) {
        bell_security_pin_reply_ready(cached, esp_timer_get_time() / 1000);
    }
}

static void worker(void *arg)
{
    (void)arg;
#ifdef CONFIG_SMARTBELL_TASK_STACK_DIAGNOSTICS
    bool reported_stack = false;
#endif
    worker_session_t worker_session = {0};
    for (;;) {
        maintain_radio();
        int64_t now = esp_timer_get_time();
        portENTER_CRITICAL(&state_lock);
        bool expired = session.notify_pending && now >= session.notify_deadline;
        if (expired) {
            session.notify_pending = false;
            session.notify_suspended = true;
        }
        bool awaiting_notification = session.notify_pending;
        bool authorized = authorized_locked();
        uint32_t owner = generation;
        uint32_t subscription = session.subscription_generation;
        portEXIT_CRITICAL(&state_lock);
        if (!authorized && bell_ble_transfer_reset(&transfer)) {
            ESP_LOGI(TAG, "Transfer cleared after session ended");
        }
        sync_worker_session(&worker_session, owner, subscription);
        bell_ble_transfer_expire(&transfer, now / 1000);
        if (expired) {
            ESP_LOGW(TAG, "Notification completion timed out; use TX reads or reconnect");
        }
        if (awaiting_notification) {
            vTaskDelay(pdMS_TO_TICKS(WORKER_POLL_MS));
        } else {
            rx_item_t item;
            if (xQueueReceive(rx_queue, &item, pdMS_TO_TICKS(WORKER_POLL_MS)) == pdTRUE) {
                process_write(&item, &worker_session);
                memset(&item, 0, sizeof(item));
#ifdef CONFIG_SMARTBELL_TASK_STACK_DIAGNOSTICS
                if (!reported_stack) {
                    ESP_LOGI(TAG, "Worker minimum free stack so far: %u bytes",
                             (unsigned)uxTaskGetStackHighWaterMark(NULL));
                    reported_stack = true;
                }
#endif
            }
        }
    }
}

static esp_err_t configure_advertising(const char *name)
{
    bell_ble_advertising_t packets;
    esp_err_t error = bell_ble_build_advertising(service_uuid, name, &packets);
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "Invalid advertising payload (%s)", esp_err_to_name(error));
        return error;
    }
    error = esp_ble_gap_set_device_name(name);
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "GAP name submission failed (%s)", esp_err_to_name(error));
        return error;
    }
    // Bluedroid copies the raw buffers on submission and confirms each one later.
    error = esp_ble_gap_config_adv_data_raw(packets.primary, sizeof(packets.primary));
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "Advertising data submission failed (%s)", esp_err_to_name(error));
        return error;
    }
    error = esp_ble_gap_config_scan_rsp_data_raw(packets.scan_response, packets.scan_response_length);
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "Scan response submission failed (%s)", esp_err_to_name(error));
    }
    return error;
}

static esp_err_t initialize_stack(const char *name)
{
    esp_bt_controller_config_t config = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    esp_err_t error = esp_bt_controller_init(&config);
    if (error == ESP_OK) error = esp_bt_controller_enable(ESP_BT_MODE_BLE);
    if (error == ESP_OK) ESP_LOGI(TAG, "BLE controller initialized");
    if (error == ESP_OK) error = esp_bluedroid_init();
    if (error == ESP_OK) error = esp_bluedroid_enable();
    if (error == ESP_OK) ESP_LOGI(TAG, "Bluedroid initialized");
    if (error == ESP_OK) error = bell_security_apply_pending(bell_security_revoke_bluedroid_bonds);
    if (error == ESP_OK) error = esp_ble_gap_register_callback(gap_callback);
    if (error == ESP_OK) error = esp_ble_gatts_register_callback(gatts_callback);
    if (error == ESP_OK) error = esp_ble_gatt_set_local_mtu(BELL_BLE_PREFERRED_MTU);
    if (error == ESP_OK) error = bell_security_configure_bluedroid();
    if (error == ESP_OK) error = configure_advertising(name);
    if (error == ESP_OK) error = esp_ble_gatts_app_register(APP_ID);
    return error;
}

esp_err_t bell_ble_init(void)
{
    const char *name = bell_identity_get_ble_name();
    if (name == NULL) {
        ESP_LOGE(TAG, "BLE requires a valid factory identity");
        return ESP_ERR_INVALID_STATE;
    }
    portENTER_CRITICAL(&state_lock);
    bool already_attempted = attempted;
    bool available = initialized && !setup_failed;
    attempted = true;
    portEXIT_CRITICAL(&state_lock);
    if (already_attempted) {
        return available ? ESP_OK : ESP_ERR_INVALID_STATE;
    }
    rx_queue = xQueueCreateStatic(BELL_BLE_QUEUE_DEPTH, sizeof(rx_item_t), queue_data, &queue_buffer);
    esp_err_t error = rx_queue != NULL ? initialize_stack(name) : ESP_ERR_NO_MEM;
    const char *failure_step = "Bluedroid initialization";
    if (error == ESP_OK &&
        xTaskCreateStatic(worker, "bell_ble", BELL_BLE_WORKER_STACK_BYTES, NULL, WORKER_PRIORITY,
                          worker_stack, &worker_task) == NULL) {
        failure_step = "BLE worker creation";
        error = ESP_ERR_NO_MEM;
    }
    if (error != ESP_OK) {
        setup_failure(failure_step, error);
        // No advertising has been requested yet. Release any synchronously initialized layers.
        if (esp_bluedroid_get_status() == ESP_BLUEDROID_STATUS_ENABLED) esp_bluedroid_disable();
        if (esp_bluedroid_get_status() == ESP_BLUEDROID_STATUS_INITIALIZED) esp_bluedroid_deinit();
        if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_ENABLED) esp_bt_controller_disable();
        if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_INITED) esp_bt_controller_deinit();
        return error;
    }
    portENTER_CRITICAL(&state_lock);
    initialized = true;
    portEXIT_CRITICAL(&state_lock);
    return ESP_OK;
}

esp_err_t bell_ble_start(void)
{
    portENTER_CRITICAL(&state_lock);
    bool available = initialized && !setup_failed && bell_security_is_ready();
    start_requested = available;
    portEXIT_CRITICAL(&state_lock);
    return available ? ESP_OK : ESP_ERR_INVALID_STATE;
}

esp_err_t bell_ble_stop(void)
{
    portENTER_CRITICAL(&state_lock);
    start_requested = false;
    if (session.connected) {
        session.closing = true;
    }
    portEXIT_CRITICAL(&state_lock);
    return ESP_OK;
}

bool bell_ble_is_connected(void)
{
    portENTER_CRITICAL(&state_lock);
    bool connected = session.connected;
    portEXIT_CRITICAL(&state_lock);
    return connected;
}

#endif
