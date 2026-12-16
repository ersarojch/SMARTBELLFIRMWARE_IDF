#include <assert.h>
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
static const char time_request[] = "{\"cmd\":\"GET_TIME\"}";
static const char time_reply[] = "{\"status\":\"success\",\"cmd\":\"GET_TIME\",\"rtc_ready\":true,"
                                 "\"datetime\":\"2026-12-16T10:00:00\"}";
static const char profiles_reply[] = "{\"status\":\"success\",\"cmd\":\"GET_PROFILES\",\"active_profile_id\":1,"
                                     "\"count\":1,\"profiles\":[{\"id\":1,\"name\":\"Default\",\"description\":\"\","
                                     "\"enabled\":true,\"schedule_count\":0}]}";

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

int64_t esp_timer_get_time(void) { return 1000000; }
uint32_t esp_get_free_heap_size(void) { return 0; }
uint32_t esp_get_minimum_free_heap_size(void) { return 0; }
UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t task) { (void)task; return 0; }
bool bell_security_is_ready(void) { return true; }
bool bell_security_pin_change_required(void) { return false; }
bool bell_security_restart_pending(void) { return false; }
void bell_security_pin_reply_ready(bool cached, int64_t now_ms) { (void)cached; (void)now_ms; }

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

int main(void)
{
    RUN_CASE(test_subscription_lifecycle);
    RUN_CASE(test_queue_loss_and_read_fallback);
    RUN_CASE(test_connection_stress_and_authorization);
}
