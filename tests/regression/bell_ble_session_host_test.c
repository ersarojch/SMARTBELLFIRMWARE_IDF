#include <assert.h>
#include "bell_nvs_host_mock.h"
#include "bell_storage.h"
#include "test_case.h"

// Drive the actual GATT callback handlers and worker synchronously with a fake link.
#include "bell_ble.c"

static rx_item_t queued;
static esp_gatt_status_t att_status;
static esp_gatt_rsp_t att_reply;
static unsigned notifications;
static unsigned commands;
static bool abandon_while_processing;
static bool full_queue, notification_failure;
static unsigned reset_count, refused_connections;
static int64_t mock_time_us = 1000000;
static unsigned advertising_starts;
static unsigned advertising_stops, disconnects, security_replies;
static bool accepted_security_request;
static esp_ble_sec_act_t requested_encryption;
static bool bond_table_full;
static const esp_bd_addr_t bonded_peer = {1, 2, 3, 4, 5, 6};
static unsigned scan_submissions;
static bool fail_scan_submission;
static char submitted_gap_name[BELL_BLE_NAME_MAX_BYTES + 1];
static uint8_t submitted_adv[BELL_BLE_ADV_PACKET_BYTES], submitted_scan[BELL_BLE_ADV_PACKET_BYTES];
static size_t submitted_adv_length, submitted_scan_length;
static const char time_request[] = "{\"cmd\":\"GET_TIME\"}";
static const char time_reply[] = "{\"status\":\"success\",\"cmd\":\"GET_TIME\",\"rtc_ready\":true,"
                                 "\"datetime\":\"2026-12-16T10:00:00\"}";
static const char profiles_reply[] = "{\"status\":\"success\",\"cmd\":\"GET_PROFILES\",\"active_profile_id\":1,"
                                     "\"count\":1,\"profiles\":[{\"id\":1,\"name\":\"Default\",\"description\":\"\","
                                     "\"enabled\":true,\"schedule_count\":0}]}";

static esp_bt_controller_status_t controller_status = ESP_BT_CONTROLLER_STATUS_IDLE;
static esp_bluedroid_status_t host_status = ESP_BLUEDROID_STATUS_UNINITIALIZED;
static unsigned worker_creates;

const char *bell_identity_get_ble_name(void) { return "SmartBell-AB1234"; }

esp_bt_controller_status_t esp_bt_controller_get_status(void) { return controller_status; }
esp_bluedroid_status_t esp_bluedroid_get_status(void) { return host_status; }

esp_err_t esp_bt_controller_init(esp_bt_controller_config_t *config)
{
    assert(config != NULL && controller_status == ESP_BT_CONTROLLER_STATUS_IDLE);
    controller_status = ESP_BT_CONTROLLER_STATUS_INITED;
    return ESP_OK;
}

esp_err_t esp_bt_controller_enable(esp_bt_mode_t mode)
{
    assert(mode == ESP_BT_MODE_BLE && controller_status == ESP_BT_CONTROLLER_STATUS_INITED);
    controller_status = ESP_BT_CONTROLLER_STATUS_ENABLED;
    return ESP_OK;
}

esp_err_t esp_bluedroid_init(void)
{
    assert(host_status == ESP_BLUEDROID_STATUS_UNINITIALIZED && controller_status == ESP_BT_CONTROLLER_STATUS_ENABLED);
    host_status = ESP_BLUEDROID_STATUS_INITIALIZED;
    return ESP_OK;
}

esp_err_t esp_bluedroid_enable(void)
{
    assert(host_status == ESP_BLUEDROID_STATUS_INITIALIZED);
    host_status = ESP_BLUEDROID_STATUS_ENABLED;
    return ESP_OK;
}

esp_err_t esp_bluedroid_disable(void)
{
    assert(host_status == ESP_BLUEDROID_STATUS_ENABLED);
    host_status = ESP_BLUEDROID_STATUS_INITIALIZED;
    return ESP_OK;
}

esp_err_t esp_bluedroid_deinit(void)
{
    assert(host_status == ESP_BLUEDROID_STATUS_INITIALIZED);
    host_status = ESP_BLUEDROID_STATUS_UNINITIALIZED;
    return ESP_OK;
}

esp_err_t esp_bt_controller_disable(void)
{
    assert(controller_status == ESP_BT_CONTROLLER_STATUS_ENABLED && host_status == ESP_BLUEDROID_STATUS_UNINITIALIZED);
    controller_status = ESP_BT_CONTROLLER_STATUS_INITED;
    return ESP_OK;
}

esp_err_t esp_bt_controller_deinit(void)
{
    assert(controller_status == ESP_BT_CONTROLLER_STATUS_INITED);
    controller_status = ESP_BT_CONTROLLER_STATUS_IDLE;
    return ESP_OK;
}

esp_err_t esp_ble_gap_register_callback(esp_gap_ble_cb_t callback)
{
    assert(callback == gap_callback);
    return ESP_OK;
}

esp_err_t esp_ble_gatts_register_callback(esp_gatts_cb_t callback)
{
    assert(callback == gatts_callback);
    return ESP_OK;
}

esp_err_t esp_ble_gatts_app_register(uint16_t app_id)
{
    assert(app_id == APP_ID && host_status == ESP_BLUEDROID_STATUS_ENABLED);
    return ESP_OK;
}

esp_err_t esp_ble_gatt_set_local_mtu(uint16_t mtu)
{
    assert(mtu == BELL_BLE_PREFERRED_MTU);
    return ESP_OK;
}

esp_err_t esp_ble_gap_set_security_param(esp_ble_sm_param_t type, void *value, uint8_t size)
{
    assert(type < ESP_BLE_SM_MAX_PARAM && value != NULL && size > 0);
    return ESP_OK;
}

esp_err_t esp_ble_gatts_create_attr_tab(const esp_gatts_attr_db_t *table, esp_gatt_if_t interface,
                                       uint16_t count, uint8_t instance)
{
    (void)table; (void)interface; (void)count; (void)instance;
    abort();
}

esp_err_t esp_ble_gatts_start_service(uint16_t handle) { (void)handle; abort(); }
esp_err_t esp_ble_remove_bond_device(esp_bd_addr_t peer) { (void)peer; abort(); }
TickType_t xTaskGetTickCount(void) { abort(); }
void vTaskDelay(TickType_t ticks) { (void)ticks; abort(); }

QueueHandle_t xQueueCreateStatic(UBaseType_t length, UBaseType_t item_size, uint8_t *storage, StaticQueue_t *buffer)
{
    assert(length == BELL_BLE_QUEUE_DEPTH && item_size == sizeof(rx_item_t));
    assert(storage == queue_data && buffer == &queue_buffer);
    return buffer;
}

BaseType_t xQueueReceive(QueueHandle_t queue, void *item, TickType_t ticks)
{
    (void)queue; (void)item; (void)ticks;
    abort();
}

TaskHandle_t xTaskCreateStatic(void (*entry)(void *), const char *name, uint32_t stack_bytes, void *arg,
                               UBaseType_t priority, StackType_t *stack, StaticTask_t *buffer)
{
    assert(entry == worker && strcmp(name, "bell_ble") == 0 && arg == NULL && priority == WORKER_PRIORITY);
    assert(stack_bytes == BELL_BLE_WORKER_STACK_BYTES && stack == worker_stack && buffer == &worker_task);
    assert(host_status == ESP_BLUEDROID_STATUS_ENABLED);
    ++worker_creates;
    return NULL;
}

UBaseType_t uxQueueSpacesAvailable(QueueHandle_t queue)
{
    assert(queue == rx_queue);
    return full_queue ? 0 : 1;
}

BaseType_t xQueueReset(QueueHandle_t queue)
{
    assert(queue == rx_queue);
    ++reset_count;
    queued = (rx_item_t){0};
    return pdTRUE;
}

esp_err_t esp_ble_gatts_close(esp_gatt_if_t interface, uint16_t conn_id)
{
    assert(interface == server_if && conn_id != session.conn_id);
    ++refused_connections;
    return ESP_OK;
}

BaseType_t xQueueSend(QueueHandle_t queue, const void *item, TickType_t ticks)
{
    assert(queue == rx_queue && ticks == 0);
    queued = *(const rx_item_t *)item;
    return pdTRUE;
}

esp_err_t esp_ble_gatts_send_response(esp_gatt_if_t interface, uint16_t conn_id, uint32_t trans_id,
                                      esp_gatt_status_t status, esp_gatt_rsp_t *reply)
{
    assert(interface == server_if && conn_id == session.conn_id);
    (void)trans_id;
    att_status = status;
    if (reply != NULL) {
        att_reply = *reply;
    }
    return ESP_OK;
}

esp_err_t esp_ble_gatts_send_indicate(esp_gatt_if_t interface, uint16_t conn_id, uint16_t handle,
                                      uint16_t length, uint8_t *value, bool need_confirm)
{
    assert(interface == server_if && conn_id == session.conn_id && handle == handles[TX_VALUE]);
    assert(!need_confirm && length > 0 && length <= BELL_BLE_SHORT_TX_BYTES && value != NULL);
    if (notification_failure) {
        return ESP_FAIL;
    }
    ++notifications;
    session.notify_pending = false; // The stack completes this send immediately in the fake link.
    return ESP_OK;
}

esp_err_t esp_ble_gap_set_device_name(const char *name)
{
    assert(strlen(name) <= BELL_BLE_NAME_MAX_BYTES);
    strcpy(submitted_gap_name, name);
    return ESP_OK;
}

esp_err_t esp_ble_gap_config_adv_data_raw(uint8_t *data, uint32_t length)
{
    assert(length <= sizeof(submitted_adv));
    memcpy(submitted_adv, data, length);
    submitted_adv_length = length;
    return ESP_OK;
}

esp_err_t esp_ble_gap_config_scan_rsp_data_raw(uint8_t *data, uint32_t length)
{
    assert(length <= sizeof(submitted_scan));
    memcpy(submitted_scan, data, length);
    submitted_scan_length = length;
    ++scan_submissions;
    return fail_scan_submission ? ESP_FAIL : ESP_OK;
}

esp_err_t esp_ble_gap_start_advertising(esp_ble_adv_params_t *params)
{
    assert(params == &adv_parameters && params->adv_type == ADV_TYPE_IND);
    assert(params->own_addr_type == BLE_ADDR_TYPE_PUBLIC);
    assert(ready_flags == READY_ALL && !setup_failed);
    ++advertising_starts;
    return ESP_OK;
}

esp_err_t esp_ble_gap_stop_advertising(void)
{
    assert(adv_phase == ADV_STOPPING);
    ++advertising_stops;
    return ESP_OK;
}

esp_err_t esp_ble_gap_disconnect(esp_bd_addr_t peer)
{
    assert(session.closing && memcmp(peer, session.peer, ESP_BD_ADDR_LEN) == 0);
    ++disconnects;
    return ESP_OK;
}

int esp_ble_get_bond_device_num(void) { return bond_table_full ? CONFIG_BT_SMP_MAX_BONDS : 0; }

esp_err_t esp_ble_get_bond_device_list(int *count, esp_ble_bond_dev_t *list)
{
    assert(bond_table_full && *count == CONFIG_BT_SMP_MAX_BONDS);
    for (int i = 0; i < *count; ++i) {
        memcpy(list[i].bd_addr, bonded_peer, sizeof(bonded_peer));
        list[i].bd_addr[ESP_BD_ADDR_LEN - 1] += (uint8_t)i;
    }
    return ESP_OK;
}

esp_err_t esp_ble_gap_security_rsp(esp_bd_addr_t peer, bool accept)
{
    assert(memcmp(peer, session.peer, ESP_BD_ADDR_LEN) == 0);
    accepted_security_request = accept;
    ++security_replies;
    return ESP_OK;
}

esp_err_t esp_ble_set_encryption(esp_bd_addr_t peer, esp_ble_sec_act_t mode)
{
    assert(memcmp(peer, session.peer, ESP_BD_ADDR_LEN) == 0);
    requested_encryption = mode;
    return ESP_OK;
}
esp_err_t esp_ble_passkey_reply(esp_bd_addr_t peer, bool accept, uint32_t passkey)
{
    (void)peer;
    (void)accept;
    (void)passkey;
    abort();
}
esp_err_t esp_ble_confirm_reply(esp_bd_addr_t peer, bool accept) { (void)peer; (void)accept; abort(); }

int64_t esp_timer_get_time(void) { return mock_time_us; }
uint32_t esp_get_free_heap_size(void) { return 0; }
uint32_t esp_get_minimum_free_heap_size(void) { return 0; }
UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t task) { (void)task; return 0; }
static void subscribe(bool enabled);

esp_err_t bell_commands_process(const char *request, size_t length, const bell_command_context_t *context,
                                char *reply, size_t capacity, size_t *reply_length)
{
    static const char get_profiles[] = "{\"cmd\":\"GET_PROFILES\"}";
    assert(context->authenticated && context->transport == BELL_TRANSPORT_BLE);
    ++commands;
    if (abandon_while_processing) {
        subscribe(false);
        subscribe(true);
    }
    const char *result = time_reply;
    if (length == sizeof(get_profiles) - 1 && memcmp(request, get_profiles, length) == 0) {
        result = profiles_reply;
    } else {
        assert(length == sizeof(time_request) - 1 && memcmp(request, time_request, length) == 0);
    }
    *reply_length = strlen(result);
    assert(*reply_length < capacity);
    memcpy(reply, result, *reply_length + 1);
    return ESP_OK;
}

static void expect_write(uint16_t handle, const void *value, size_t length, esp_gatt_status_t status)
{
    esp_ble_gatts_cb_param_t event = {.write = {.conn_id = session.conn_id, .handle = handle,
                                               .need_rsp = true, .len = length, .value = (uint8_t *)value}};
    write_attribute(server_if, &event);
    assert(att_status == status);
}

static void write_value(uint16_t handle, const void *value, size_t length)
{
    expect_write(handle, value, length, ESP_GATT_OK);
}

static void subscribe(bool enabled)
{
    uint8_t cccd[] = {enabled, 0};
    write_value(handles[TX_CCCD], cccd, sizeof(cccd));
}

static void read_tx(const char *expected, bool prefix)
{
    esp_ble_gatts_cb_param_t event = {.read = {.conn_id = session.conn_id, .handle = handles[TX_VALUE], .need_rsp = true}};
    read_attribute(server_if, &event);
    size_t length = strlen(expected);
    assert(att_status == ESP_GATT_OK);
    assert(prefix ? att_reply.attr_value.len >= length : att_reply.attr_value.len == length);
    assert(memcmp(att_reply.attr_value.value, expected, length) == 0);
}

static void send_command(worker_session_t *worker, const char *text)
{
    write_value(handles[RX_VALUE], text, strlen(text));
    process_write(&queued, worker);
}

static void test_subscription_lifecycle(void)
{
    start_requested = true;
    server_if = 1;
    generation = 1;
    session = (ble_session_t){.connected = true, .conn_id = 1, .mtu = 247,
                              .authenticated = true, .bonded = true, .encrypted = true};
    handles[TX_VALUE] = 2;
    handles[TX_CCCD] = 3;
    handles[RX_VALUE] = 4;
    worker_session_t worker = {0};

    subscribe(true);
    read_tx(ready_text, false);
    send_command(&worker, "{\"cmd\":\"GET_PROFILES\"}");
    read_tx("@START:", true);
    send_command(&worker, time_request);
    read_tx("@ERROR:TX_BUSY", false);
    send_command(&worker, "@NEXT");
    read_tx("@DATA:1:", true);
    write_value(handles[RX_VALUE], "@NEXT", 5);
    rx_item_t abandoned = queued;

    // The client times out, unsubscribes, then retries without disconnecting.
    subscribe(false);
    subscribe(true);
    assert(notifications == 3 && commands == 1);
    read_tx("@DATA:1:", true);
    process_write(&abandoned, &worker);
    assert(notifications == 3 && commands == 1);
    send_command(&worker, time_request);
    read_tx(time_reply, false);
    assert(notifications == 4 && commands == 2);

    // A result that finishes after the app has unsubscribed cannot replace the last cached frame.
    abandon_while_processing = true;
    send_command(&worker, "{\"cmd\":\"GET_PROFILES\"}");
    abandon_while_processing = false;
    read_tx(time_reply, false);
    assert(notifications == 4 && commands == 3);

    // Dropping the subscription also discards a partial RX. Short reads still work.
    send_command(&worker, "@BEGIN");
    send_command(&worker, time_request);
    subscribe(false);
    read_tx(time_reply, false);
    send_command(&worker, "@END");
    read_tx("@ERROR:NO_RX_TRANSFER", false);
    send_command(&worker, time_request);
    read_tx(time_reply, false);
    assert(notifications == 4 && commands == 4);

}

static void test_queue_loss_and_read_fallback(void)
{
    worker_session_t worker = {0};
    // Simulate the existing worker's state after the preceding subscription has ended.
    worker.generation = generation;
    worker.subscription_generation = session.subscription_generation;
    worker.rx_sequence = session.rx_sequence;
    subscribe(true);
    unsigned before = commands, notified = notifications;
    send_command(&worker, "@BEGIN");
    full_queue = true;
    expect_write(handles[RX_VALUE], time_request, strlen(time_request), ESP_GATT_BUSY);
    full_queue = false;
    send_command(&worker, "@END");
    read_tx("@ERROR:NO_RX_TRANSFER", false);
    assert(commands == before && notifications == notified + 1);
    send_command(&worker, "@CANCEL");
    notification_failure = true;
    send_command(&worker, time_request);
    read_tx(time_reply, false);
    assert(!session.notify_pending && commands == before + 1 && notifications == notified + 1);
    notification_failure = false;
    subscribe(false);
}

static void close_mock_peer(void)
{
    esp_ble_gatts_cb_param_t event = {.disconnect = {.conn_id = session.conn_id}};
    memcpy(event.disconnect.remote_bda, session.peer, sizeof(session.peer));
    disconnected(&event);
    assert(!session.connected && !session.subscribed && !session.authenticated && session.tx_length == 0);
    assert(advertise_after == esp_timer_get_time() + BELL_BLE_RESTART_ADV_MS * 1000);
}

static void test_connection_stress_and_authorization(void)
{
    close_mock_peer();
    ready_flags = READY_ALL;
    worker_session_t worker = {0};
    rx_item_t late = {0};
    unsigned before = commands, reset_before = reset_count;
    for (unsigned cycle = 0; cycle < 100; ++cycle) {
        esp_ble_gatts_cb_param_t event = {.connect = {.conn_id = 1}};
        connected(&event, server_if);
        assert(session.connected && session.mtu == ATT_DEFAULT_MTU);
        if (cycle == 0) {
            event.connect.conn_id = 2;
            connected(&event, server_if);
            assert(session.conn_id == 1 && refused_connections == 1);
        }
        session.encrypted = true;
        expect_write(handles[RX_VALUE], time_request, strlen(time_request), ESP_GATT_INSUF_AUTHENTICATION);
        const uint8_t enable[] = {1, 0};
        expect_write(handles[TX_CCCD], enable, sizeof(enable), ESP_GATT_INSUF_AUTHENTICATION);
        session.authenticated = session.bonded = true;
        session.mtu = cycle % 2 == 0 ? 23 : 247;
        subscribe(true);
        read_tx(ready_text, false);
        process_write(&late, &worker);
        assert(commands == before + cycle);
        send_command(&worker, time_request);
        if (session.mtu == 23) {
            read_tx("@START:", true);
        } else {
            read_tx(time_reply, false);
        }
        write_value(handles[RX_VALUE], "@NEXT", 5);
        late = queued;
        close_mock_peer();
        process_write(&late, &worker);
        assert(commands == before + cycle + 1);
    }
    assert(reset_count == reset_before + 100);
    puts("METRIC {\"ble_connection_cycles\":100,\"ble_unauthenticated_att_rejections\":200}");
}

static void test_gatt_profile_properties(void)
{
    // Flutter resolves RX and TX and checks their advertised properties before authenticating.
    assert(attributes[SERVICE].att_desc.length == sizeof(service_uuid));
    assert(attributes[SERVICE].att_desc.value == service_uuid);
    assert(attributes[RX_DECL].att_desc.value[0] == ESP_GATT_CHAR_PROP_BIT_WRITE);
    assert(attributes[TX_DECL].att_desc.value[0] == (ESP_GATT_CHAR_PROP_BIT_READ | ESP_GATT_CHAR_PROP_BIT_NOTIFY));
    assert(attributes[RX_VALUE].att_desc.uuid_p == rx_uuid && attributes[RX_VALUE].att_desc.perm == SECURE_WRITE);
    assert(attributes[TX_VALUE].att_desc.uuid_p == tx_uuid && attributes[TX_VALUE].att_desc.perm == SECURE_READ);
    assert(attributes[TX_CCCD].att_desc.perm == (SECURE_READ | SECURE_WRITE));
}

static void test_advertising_configuration(void)
{
    const char name[] = "SmartBell-AB1234";
    assert(configure_advertising(name) == ESP_OK);
    assert(strcmp(submitted_gap_name, name) == 0);
    assert(adv_parameters.adv_int_min == BELL_BLE_ADV_INTERVAL_MIN);
    assert(adv_parameters.adv_int_max == BELL_BLE_ADV_INTERVAL_MAX);
    const uint8_t expected_header[] = {2, 0x01, 0x06, 17, 0x07};
    const uint8_t expected_intervals[] = {5, 0x12, 0x20, 0, 0x40, 0};
    assert(submitted_adv_length == 21 && scan_submissions == 1);
    assert(memcmp(submitted_adv, expected_header, sizeof(expected_header)) == 0);
    assert(memcmp(submitted_adv + sizeof(expected_header), service_uuid, sizeof(service_uuid)) == 0);
    assert(submitted_scan_length == 24 && submitted_scan[0] == sizeof(name) && submitted_scan[1] == 0x09);
    assert(memcmp(submitted_scan + 2, name, sizeof(name) - 1) == 0);
    assert(memcmp(submitted_scan + sizeof(name) + 1, expected_intervals, sizeof(expected_intervals)) == 0);

    const char longest[] = "ABCDEFGHIJKLMNOPQRSTUV-AB1234";
    assert(configure_advertising(longest) == ESP_OK && submitted_scan_length == 31);
    assert(submitted_scan[0] == 30 && submitted_scan[1] == 0x09);
    assert(memcmp(submitted_scan + 2, longest, sizeof(longest) - 1) == 0);
    assert(configure_advertising("ABCDEFGHIJKLMNOPQRSTUVW-AB1234") == ESP_ERR_INVALID_SIZE);
    assert(scan_submissions == 2);
    fail_scan_submission = true;
    assert(configure_advertising(name) == ESP_FAIL && scan_submissions == 3);
    fail_scan_submission = false;
}

static void test_advertising_completion_and_restart(void)
{
    start_requested = true;
    ready_flags = READY_SERVICE;
    adv_phase = ADV_IDLE;
    advertise_after = 0;
    esp_ble_gap_cb_param_t event = {.adv_data_raw_cmpl.status = ESP_BT_STATUS_SUCCESS};
    gap_callback(ESP_GAP_BLE_ADV_DATA_RAW_SET_COMPLETE_EVT, &event);
    maintain_radio();
    assert(advertising_starts == 0);
    event.scan_rsp_data_raw_cmpl.status = ESP_BT_STATUS_FAIL;
    gap_callback(ESP_GAP_BLE_SCAN_RSP_DATA_RAW_SET_COMPLETE_EVT, &event);
    maintain_radio();
    assert(setup_failed && advertising_starts == 0);

    setup_failed = false;
    ready_flags = READY_SERVICE;
    event.scan_rsp_data_raw_cmpl.status = ESP_BT_STATUS_SUCCESS;
    gap_callback(ESP_GAP_BLE_SCAN_RSP_DATA_RAW_SET_COMPLETE_EVT, &event);
    maintain_radio();
    assert(advertising_starts == 0);
    event.adv_data_raw_cmpl.status = ESP_BT_STATUS_SUCCESS;
    gap_callback(ESP_GAP_BLE_ADV_DATA_RAW_SET_COMPLETE_EVT, &event);
    maintain_radio();
    assert(advertising_starts == 1 && adv_phase == ADV_STARTING);
    event.adv_start_cmpl.status = ESP_BT_STATUS_SUCCESS;
    gap_callback(ESP_GAP_BLE_ADV_START_COMPLETE_EVT, &event);
    assert(adv_phase == ADV_ACTIVE);

    esp_ble_gatts_cb_param_t peer = {.connect.conn_id = 1};
    server_if = 1;
    connected(&peer, server_if);
    assert(session.connected);
    close_mock_peer();
    maintain_radio();
    assert(advertising_starts == 1 && adv_phase == ADV_IDLE);
    mock_time_us = advertise_after;
    maintain_radio();
    assert(advertising_starts == 2 && adv_phase == ADV_STARTING && scan_submissions == 3);
}

static void open_mock_peer(const uint8_t *peer)
{
    esp_ble_gatts_cb_param_t event = {.connect.conn_id = 1};
    memcpy(event.connect.remote_bda, peer, ESP_BD_ADDR_LEN);
    connected(&event, server_if);
    assert(session.connected && session.conn_id == 1);
}

static void security_request(void)
{
    esp_ble_gap_cb_param_t event = {0};
    memcpy(event.ble_security.ble_req.bd_addr, session.peer, sizeof(session.peer));
    gap_callback(ESP_GAP_BLE_SEC_REQ_EVT, &event);
}

static void authentication_complete(bool success, esp_ble_auth_req_t mode, esp_ble_auth_fail_rsn_t reason)
{
    esp_ble_gap_cb_param_t event = {.ble_security.auth_cmpl = {.success = success, .auth_mode = mode,
                                                             .fail_reason = reason}};
    memcpy(event.ble_security.auth_cmpl.bd_addr, session.peer, sizeof(session.peer));
    gap_callback(ESP_GAP_BLE_AUTH_CMPL_EVT, &event);
}

static void init_mock_security(bool configured)
{
    if (configured) {
        uint32_t pin = strcmp(BELL_SECURITY_FACTORY_PIN_TEXT, "000571") == 0 ? 570 : 571;
        mock_nvs_pairpin = (mock_nvs_scalar_t){NVS_TYPE_U32, pin};
        mock_nvs_needchg = (mock_nvs_scalar_t){NVS_TYPE_U8, 0};
    }
    assert(bell_storage_init() == ESP_OK && bell_security_init() == ESP_OK);
}

static void service_ready(void)
{
    start_requested = true;
    ready_flags = READY_ALL;
    server_if = 1;
    handles[TX_VALUE] = 2;
    handles[TX_CCCD] = 3;
    handles[RX_VALUE] = 4;
}

static void test_factory_advertising_and_reconnect_after_idle(void)
{
    // Preserve the factory PIN and completion marker from a build with the former setup window.
    mock_nvs_pairpin = (mock_nvs_scalar_t){NVS_TYPE_U32, (uint32_t)strtoul(BELL_SECURITY_FACTORY_PIN_TEXT, NULL, 10)};
    mock_nvs_needchg = (mock_nvs_scalar_t){NVS_TYPE_U8, 1};
    mock_nvs_setup_used = (mock_nvs_scalar_t){NVS_TYPE_U8, 1};
    init_mock_security(false);
    assert(bell_security_pin_change_required() && mock_nvs_security_commits == 0);
    service_ready();
    maintain_radio();
    assert(advertising_starts == 1 && adv_phase == ADV_STARTING);
    esp_ble_gap_cb_param_t event = {.adv_start_cmpl.status = ESP_BT_STATUS_SUCCESS};
    gap_callback(ESP_GAP_BLE_ADV_START_COMPLETE_EVT, &event);

    mock_time_us += INT64_C(3600000000);
    maintain_radio();
    assert(advertising_starts == 1 && advertising_stops == 0 && adv_phase == ADV_ACTIVE);
    const esp_bd_addr_t peer = {0};
    open_mock_peer(peer);
    expect_write(handles[RX_VALUE], time_request, strlen(time_request), ESP_GATT_INSUF_AUTHENTICATION);
    const uint8_t enable[] = {1, 0};
    expect_write(handles[TX_CCCD], enable, sizeof(enable), ESP_GATT_INSUF_AUTHENTICATION);
    esp_ble_gatts_cb_param_t read = {.read = {.conn_id = session.conn_id, .handle = handles[TX_VALUE],
                                             .need_rsp = true}};
    read_attribute(server_if, &read);
    assert(att_status == ESP_GATT_INSUF_AUTHENTICATION);

    security_request();
    assert(security_replies == 0);
    maintain_radio();
    assert(security_replies == 1 && accepted_security_request && !authorized_locked());
    authentication_complete(true, ESP_LE_AUTH_REQ_SC_MITM_BOND, 0);
    assert(authorized_locked());
    session.mtu = 247;
    subscribe(true);
    worker_session_t worker = {0};
    mock_time_us += INT64_C(3600000000);
    maintain_radio();
    assert(authorized_locked() && disconnects == 0);
    send_command(&worker, time_request);
    read_tx(time_reply, false);
    send_command(&worker, "@BEGIN");
    send_command(&worker, time_request);
    write_value(handles[RX_VALUE], "@END", 4);
    rx_item_t old_end = queued;
    unsigned notified = notifications;

    close_mock_peer();
    process_write(&old_end, &worker);
    assert(commands == 1 && notifications == notified);
    assert(!publish_response(&old_end, time_reply, strlen(time_reply), true));
    assert(bell_ble_transfer_reset(&transfer)); // The worker does this after losing authorization.
    maintain_radio();
    assert(advertising_starts == 1 && adv_phase == ADV_IDLE);
    mock_time_us = advertise_after;
    maintain_radio();
    assert(advertising_starts == 2 && adv_phase == ADV_STARTING);
    gap_callback(ESP_GAP_BLE_ADV_START_COMPLETE_EVT, &event);
}

static void test_pairing_retries_and_bonded_reconnect(void)
{
    init_mock_security(true);
    service_ready();
    esp_bd_addr_t peer = {0};
    // Exceed the previous maximum in the time it used to take to reach lockout.
    for (unsigned i = 0; i < 21; ++i) {
        open_mock_peer(peer);
        maintain_radio();
        assert(!session.closing && requested_encryption == ESP_BLE_SEC_ENCRYPT_MITM);
        authentication_complete(false, 0, ESP_AUTH_SMP_CONFIRM_VALUE_FAIL);
        assert(session.closing && !session.authenticated);
        maintain_radio();
        assert(disconnects == i + 1);
        close_mock_peer();
        mock_time_us = advertise_after;
    }
    open_mock_peer(peer);
    security_request();
    maintain_radio();
    assert(accepted_security_request && !authorized_locked());
    authentication_complete(true, ESP_LE_AUTH_REQ_SC_MITM_BOND, 0);
    assert(authorized_locked());
    close_mock_peer();

    bond_table_full = true;
    open_mock_peer(bonded_peer);
    maintain_radio();
    assert(!authorized_locked() && requested_encryption == ESP_BLE_SEC_ENCRYPT_MITM);
    authentication_complete(true, ESP_LE_AUTH_REQ_SC_MITM_BOND, 0);
    assert(authorized_locked());
    close_mock_peer();

    // A new peer cannot evict a saved bond at capacity.
    open_mock_peer(peer);
    maintain_radio();
    assert(session.closing && !authorized_locked());
    close_mock_peer();

    open_mock_peer(bonded_peer);
    esp_ble_gap_cb_param_t passkey_event = {0};
    memcpy(passkey_event.ble_security.key_notif.bd_addr, bonded_peer, sizeof(bonded_peer));
    gap_callback(ESP_GAP_BLE_PASSKEY_NOTIF_EVT, &passkey_event);
    assert(!session.closing && !authorized_locked());
    maintain_radio();
    authentication_complete(true, ESP_LE_AUTH_REQ_SC_BOND, 0);
    assert(session.closing && !authorized_locked() && mock_nvs_security_commits == 0);
}

static void test_worker_creation_failure_releases_stack(void)
{
    init_mock_security(true);
    assert(bell_ble_init() == ESP_ERR_NO_MEM && worker_creates == 1);
    assert(host_status == ESP_BLUEDROID_STATUS_UNINITIALIZED && controller_status == ESP_BT_CONTROLLER_STATUS_IDLE);
    assert(bell_ble_start() == ESP_ERR_INVALID_STATE && advertising_starts == 0);
    assert(bell_ble_init() == ESP_ERR_INVALID_STATE && worker_creates == 1);
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "factory-advertising") == 0) {
        RUN_CASE(test_factory_advertising_and_reconnect_after_idle);
        return 0;
    }
    if (argc == 2 && strcmp(argv[1], "pairing-retry") == 0) {
        RUN_CASE(test_pairing_retries_and_bonded_reconnect);
        return 0;
    }
    if (argc == 2 && strcmp(argv[1], "worker-allocation-fault") == 0) {
        RUN_CASE(test_worker_creation_failure_releases_stack);
        return 0;
    }
    assert(argc == 1);
    init_mock_security(true);
    RUN_CASE(test_gatt_profile_properties);
    RUN_CASE(test_advertising_configuration);
    RUN_CASE(test_advertising_completion_and_restart);
    RUN_CASE(test_subscription_lifecycle);
    RUN_CASE(test_queue_loss_and_read_fallback);
    RUN_CASE(test_connection_stress_and_authorization);
}
