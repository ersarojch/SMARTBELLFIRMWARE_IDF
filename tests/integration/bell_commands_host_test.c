#define _XOPEN_SOURCE 700
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bell_commands.h"
#include "bell_ble_transfer.h"
#include "bell_config.h"
#include "bell_nvs_host_mock.h"
#include "bell_json.h"
#include "bell_holidays.h"
#include "bell_output.h"
#include "bell_profiles.h"
#include "bell_schedule.h"
#include "bell_security.h"
#include "bell_security_runtime.h"
#include "bell_storage.h"
#include "cJSON.h"
#include "rtc_driver.h"
#include "test_case.h"

static const bell_command_context_t uart = {.transport = BELL_TRANSPORT_UART};
static const bell_command_context_t ble = {.transport = BELL_TRANSPORT_BLE, .authenticated = true};
static const bell_command_context_t factory_ble = {.transport = BELL_TRANSPORT_BLE, .authenticated = true,
                                                    .pin_change_required = true};
static const char invalid_json[] = "{\"status\":\"error\",\"cmd\":\"UNKNOWN\",\"message\":\"Invalid JSON command\"}";
static const char unknown_cmd[] = "{\"status\":\"error\",\"cmd\":\"UNKNOWN\",\"message\":\"cmd must be a string\"}";
static const char bad_duration[] = "{\"status\":\"error\",\"cmd\":\"TEST_BELL\",\"message\":\"duration must be 1000..60000 milliseconds\"}";
static const char ring_started[] = "{\"status\":\"success\",\"cmd\":\"TEST_BELL\",\"message\":\"Manual LED test started\"}";
static const char ring_stopped[] = "{\"status\":\"success\",\"cmd\":\"STOP_BELL\",\"message\":\"Bell stopped and pending rings cleared\"}";

static size_t allocation_budget = SIZE_MAX;
static size_t live_allocations;
static size_t peak_allocations, total_allocations;
static unsigned start_calls, stop_calls, set_calls;
static uint32_t last_duration;
static bool ringing;
static esp_err_t rtc_read_result, rtc_set_result, bell_start_result, bell_stop_result;
static rtc_datetime_t written_time;

static void *counted_alloc(size_t size)
{
    if (allocation_budget == 0) {
        return NULL;
    }
    --allocation_budget;
    void *memory = malloc(size);
    if (memory != NULL) {
        ++live_allocations;
        ++total_allocations;
        if (peak_allocations < live_allocations) {
            peak_allocations = live_allocations;
        }
    }
    return memory;
}

static void counted_free(void *memory)
{
    if (memory != NULL) {
        assert(live_allocations > 0);
        --live_allocations;
        free(memory);
    }
}

esp_err_t rtc_driver_get_time(rtc_datetime_t *datetime)
{
    if (rtc_read_result == ESP_OK) {
        *datetime = (rtc_datetime_t){.year = 2026, .month = 12, .day = 15,
                                    .hour = 10, .minute = 56, .second = 0, .day_of_week = 2};
    }
    return rtc_read_result;
}

esp_err_t rtc_driver_set_time(const rtc_datetime_t *datetime)
{
    ++set_calls;
    written_time = *datetime;
    return rtc_set_result;
}

esp_err_t bell_output_start(uint32_t duration_ms)
{
    assert(!ringing);
    ++start_calls;
    last_duration = duration_ms;
    if (bell_start_result == ESP_OK) {
        ringing = true;
    }
    return bell_start_result;
}

esp_err_t bell_output_stop(void)
{
    ++stop_calls;
    if (bell_stop_result == ESP_OK) {
        ringing = false;
    }
    return bell_stop_result;
}

bool bell_output_is_ringing(void)
{
    return ringing;
}

static void expect_reply(const bell_command_context_t *context, const char *input, size_t size, const char *expected)
{
    char result[BELL_UART_MAX_RESPONSE_BYTES + 1];
    size_t received;
    assert(bell_commands_process(input, size, context, result, sizeof(result), &received) == ESP_OK);
    if (strcmp(result, expected) != 0) {
        fprintf(stderr, "Request: %.*s\nExpected: %s\nReceived: %s\n", (int)size, input, expected, result);
        abort();
    }
    assert(received == strlen(expected) && live_allocations == 0);
}

static void expect_uart(const char *input, const char *expected)
{
    expect_reply(&uart, input, strlen(input), expected);
}

static void test_malformed_requests(void)
{
    static const char *const malformed[] = {
        "", "[]", "null", "{", "{\"cmd\":\"TEST_BELL\",\"duration\":3000,}",
        "{\"cmd\":\"TEST_BELL\",\"duration\":03000}",
        "{\"cmd\":\"TEST_BELL\",\"duration\":3000.}",
        "{\"cmd\":\"TEST_BELL\",\"duration\":3000e}",
        "{\"cmd\":\"TEST_BELL\",\"duration\":3000}{}",
        "{\"cmd\":\"TEST_BELL\",\"duration\":3000}\x01",
        "{\"cmd\":\"TEST_BELL\\u0000\",\"duration\":3000}",
        "{\"cmd\":\"TEST_BELL\",\"duration\":3000,\"extra\":\"\\u12g4\"}",
        "{\"cmd\":\"TEST_BELL\",\"duration\":3000,\"extra\":\"\xc0\x80\"}",
        "{\"cmd\":\"TEST_BELL\",\"duration\":3000,\"extra\":\"\n\"}",
        "{\"cmd\":\"GET_TIME\",\"cmd\":\"TEST_BELL\",\"duration\":3000}",
        "{\"cmd\":\"TEST_BELL\",\"duration\":3000,\"deep\":[[[[[[[[[[0]]]]]]]]]]}",
    };
    for (size_t i = 0; i < sizeof(malformed) / sizeof(malformed[0]); ++i) {
        expect_uart(malformed[i], invalid_json);
    }
    static const char input_nul[] = "{\"cmd\":\"TEST_BELL\",\"duration\":3000}\0";
    expect_reply(&uart, input_nul, sizeof(input_nul) - 1, invalid_json);
    expect_uart("{}", unknown_cmd);
    expect_uart("{\"Cmd\":\"TEST_BELL\"}", unknown_cmd);
    expect_uart("{\"cmd\":12}", unknown_cmd);
    expect_uart("{\"cmd\":null}", unknown_cmd);
    expect_uart("{\"cmd\":\"TEST_BELL\",\"duration\":0,\"dura\\u0074ion\":3000}",
                "{\"status\":\"error\",\"cmd\":\"TEST_BELL\",\"message\":\"Invalid JSON command\"}");
    expect_uart("{\"cmd\":\"TEST_BELL\"}", bad_duration);
    expect_uart("{\"cmd\":\"TEST_BELL\",\"duration\":\"3000\"}", bad_duration);
    expect_uart("{\"cmd\":\"TEST_BELL\",\"duration\":true}", bad_duration);
    expect_uart("{\"cmd\":\"TEST_BELL\",\"duration\":-1000}", bad_duration);
    expect_uart("{\"cmd\":\"TEST_BELL\",\"duration\":3e3}", bad_duration);
    expect_uart("{\"cmd\":\"TEST_BELL\",\"duration\":999}", bad_duration);
    expect_uart("{\"cmd\":\"TEST_BELL\",\"duration\":60001}", bad_duration);
    expect_uart("{\"cmd\":\"TEST_BELL\",\"nested\":{\"duration\":1000},\"duration\":3000.0}", bad_duration);
    expect_uart("{\"cmd\":\"TEST_BELL\",\"duration\":1e600}", bad_duration);
    assert(start_calls == 0);
}

static void test_bell_commands(void)
{
    expect_uart("{\"extra\":[[1.5],{\"duration\":3e3}],\"c\\u006dd\":\"TEST_BELL\",\"duration\":1000}", ring_started);
    assert(start_calls == 1 && last_duration == 1000 && ringing);
    expect_uart("{\"cmd\":\"TEST_BELL\",\"duration\":60000}",
                "{\"status\":\"error\",\"cmd\":\"TEST_BELL\",\"message\":\"Bell is already ringing\"}");
    assert(start_calls == 1 && last_duration == 1000);
    expect_uart("{\"cmd\":\"STOP_BELL\"}", ring_stopped);
    assert(!ringing && stop_calls == 1);
    expect_uart("{\"cmd\":\"TEST_BELL\",\"duration\":60000}", ring_started);
    assert(start_calls == 2 && last_duration == 60000 && ringing);
    expect_uart("{\"cmd\":\"STOP_BELL\"}", ring_stopped);
    expect_uart("{\"cmd\":\"STOP_BELL\"}", ring_stopped);
    assert(!ringing && stop_calls == 3);

    bell_start_result = ESP_FAIL;
    expect_uart("{\"cmd\":\"TEST_BELL\",\"duration\":3000}",
                "{\"status\":\"error\",\"cmd\":\"TEST_BELL\",\"message\":\"Unable to start bell\"}");
    bell_stop_result = ESP_FAIL;
    expect_uart("{\"cmd\":\"STOP_BELL\"}",
                "{\"status\":\"error\",\"cmd\":\"STOP_BELL\",\"message\":\"Unable to stop bell\"}");
}

static void test_rtc_commands(void)
{
    static const char time_ok[] = "{\"status\":\"success\",\"cmd\":\"GET_TIME\",\"rtc_ready\":true,\"datetime\":\"2026-12-15T10:56:00\"}";
    static const char time_bad[] = "{\"status\":\"error\",\"cmd\":\"GET_TIME\",\"rtc_ready\":false,\"datetime\":null}";
    static const char get_time[] = {'{','"','c','m','d','"',':','"','G','E','T','_','T','I','M','E','"','}'};
    expect_reply(&uart, get_time, sizeof(get_time), time_ok);
    expect_reply(&factory_ble, get_time, sizeof(get_time), time_ok);
    rtc_read_result = ESP_ERR_INVALID_RESPONSE;
    expect_uart("{\"cmd\":\"GET_TIME\"}", time_bad);
    expect_reply(&factory_ble, get_time, sizeof(get_time), time_bad);
    rtc_read_result = ESP_ERR_TIMEOUT;
    expect_uart("{\"cmd\":\"GET_TIME\"}", time_bad);
    expect_uart("{\"cmd\":\"SYNC_RTC\",\"datetime\":1}",
                "{\"status\":\"error\",\"cmd\":\"SYNC_RTC\",\"message\":\"datetime is required: YYYY-MM-DDTHH:MM:SS\"}");
    expect_uart("{\"cmd\":\"SYNC_RTC\",\"datetime\":\"2028-02-29 08:30:00\"}",
                "{\"status\":\"error\",\"cmd\":\"SYNC_RTC\",\"message\":\"Invalid local datetime; use YYYY-MM-DDTHH:MM:SS\"}");
    assert(set_calls == 0);
    rtc_set_result = ESP_ERR_INVALID_ARG;
    expect_uart("{\"cmd\":\"SYNC_RTC\",\"datetime\":\"2027-02-29T08:30:00\"}",
                "{\"status\":\"error\",\"cmd\":\"SYNC_RTC\",\"message\":\"Invalid local datetime; use YYYY-MM-DDTHH:MM:SS\"}");
    rtc_set_result = ESP_ERR_INVALID_RESPONSE;
    expect_uart("{\"cmd\":\"SYNC_RTC\",\"datetime\":\"2028-02-29T08:30:00\"}",
                "{\"status\":\"error\",\"cmd\":\"SYNC_RTC\",\"message\":\"Unable to synchronize DS3231 RTC\"}");
    rtc_set_result = ESP_OK;
    expect_uart("{\"cmd\":\"SYNC_RTC\",\"datetime\":\"2028-02-29T08:30:00\"}",
                "{\"status\":\"success\",\"cmd\":\"SYNC_RTC\",\"message\":\"DS3231 RTC synchronized to supplied local date/time\"}");
    assert(set_calls == 3 && written_time.year == 2028 && written_time.month == 2 && written_time.day == 29 &&
           written_time.hour == 8 && written_time.minute == 30 && written_time.second == 0);
}

static void test_limits_and_access(void)
{
    char padded[BELL_BLE_MAX_JSON_BYTES + 1];
    memset(padded, ' ', sizeof(padded));
    static const char unknown[] = "{\"cmd\":\"COPY_HOLIDAY\"}";
    static const char reply[] = "{\"status\":\"error\",\"cmd\":\"COPY_HOLIDAY\",\"message\":\"Unknown command\"}";
    memcpy(padded, unknown, sizeof(unknown) - 1);
    expect_reply(&uart, padded, BELL_UART_MAX_JSON_BYTES, reply);
    expect_reply(&uart, padded, BELL_UART_MAX_JSON_BYTES + 1,
                 "{\"status\":\"error\",\"cmd\":\"UNKNOWN\",\"message\":\"Command too long (max 1200 chars)\"}");
    expect_reply(&ble, padded, BELL_BLE_MAX_JSON_BYTES, reply);
    expect_reply(&ble, padded, sizeof(padded),
                 "{\"status\":\"error\",\"cmd\":\"UNKNOWN\",\"message\":\"Command too long (max 3500 chars)\"}");
    expect_uart("{\"cmd\":\"CHANGE_PIN\"}", "{\"status\":\"error\",\"cmd\":\"CHANGE_PIN\",\"message\":\"Unknown command\"}");
    expect_uart("{\"cmd\":\"SET_TIME\"}", "{\"status\":\"error\",\"cmd\":\"SET_TIME\",\"message\":\"Unknown command\"}");
    expect_uart("{\"cmd\":\"get_time\"}", "{\"status\":\"error\",\"cmd\":\"get_time\",\"message\":\"Unknown command\"}");
    expect_uart("{\"cmd\":\"Bell ☀\\n\"}", "{\"status\":\"error\",\"cmd\":\"Bell ☀\\n\",\"message\":\"Unknown command\"}");

    static const char ring[] = "{\"cmd\":\"TEST_BELL\",\"duration\":3000}";
    unsigned starts_before = start_calls;
    char response[BELL_COMMAND_MIN_RESPONSE_CAPACITY];
    size_t length = 1;
    const bell_command_context_t unauthed = {.transport = BELL_TRANSPORT_BLE};
    assert(bell_commands_process(ring, sizeof(ring) - 1, &uart, response, sizeof(response) - 1, &length) == ESP_ERR_INVALID_SIZE);
    assert(length == 0);
    assert(bell_commands_process(ring, sizeof(ring) - 1, &unauthed, response, sizeof(response), &length) == ESP_ERR_INVALID_STATE);
    assert(length == 0 && response[0] == '\0' && start_calls == starts_before);

    allocation_budget = 0;
    expect_uart(ring, invalid_json);
    assert(start_calls == starts_before);
    for (size_t budget = 1; budget < 9; ++budget) {
        allocation_budget = budget;
        assert(bell_commands_process(ring, sizeof(ring) - 1, &unauthed, response, sizeof(response), &length) == ESP_ERR_INVALID_STATE);
        assert(bell_commands_process(unknown, sizeof(unknown) - 1, &uart, response, sizeof(response), &length) == ESP_OK);
        assert(strcmp(response, invalid_json) == 0 || strcmp(response, reply) == 0);
        assert(live_allocations == 0);
    }
}

static void test_ble_security_dispatch(void)
{
    static const char security[] = "{\"cmd\":\"GET_SECURITY_STATUS\"}";
    static const char list[] = "{\"cmd\":\"GET_SCHEDULES\"}";
    static const char change[] = "{\"cmd\":\"CHANGE_PIN\",\"current_pin\":\"123456\",\"new_pin\":\"654321\"}";
    static const char required[] =
        "{\"status\":\"error\",\"cmd\":\"SECURITY\",\"message\":\"Change default pairing PIN first\"}";
    char reply[BELL_COMMAND_MIN_RESPONSE_CAPACITY];
    const char *const status = "{\"status\":\"success\",\"cmd\":\"GET_SECURITY_STATUS\","
                               "\"pin_change_required\":%s,\"reset_gpio\":%d}";
    snprintf(reply, sizeof(reply), status, "true", BELL_SECURITY_RESET_GPIO);
    expect_reply(&factory_ble, security, sizeof(security) - 1,
                 reply);
    snprintf(reply, sizeof(reply), status, "false", BELL_SECURITY_RESET_GPIO);
    expect_reply(&ble, security, sizeof(security) - 1, reply);
    expect_uart(security, "{\"status\":\"error\",\"cmd\":\"GET_SECURITY_STATUS\",\"message\":\"Unknown command\"}");
    expect_reply(&factory_ble, list, sizeof(list) - 1, required);
    expect_reply(&factory_ble, "{", 1, required);
    expect_reply(&factory_ble, change, sizeof(change) - 1,
                 "{\"status\":\"error\",\"cmd\":\"CHANGE_PIN\",\"message\":\"Security NVS unavailable\"}");

    static const char *const mutations[] = {
        "{\"cmd\":\"TEST_BELL\",\"duration\":3000}", "{\"cmd\":\"STOP_BELL\"}",
        "{\"cmd\":\"SYNC_RTC\",\"datetime\":\"2026-12-15T09:04:40\"}",
        "{\"cmd\":\"CLEAR_SCHEDULES\",\"confirm\":true}",
        "{\"cmd\":\"SET_ACTIVE_PROFILE\",\"id\":2}",
        "{\"cmd\":\"DELETE_HOLIDAY\",\"id\":1}"
    };
    unsigned starts_before = start_calls;
    for (size_t i = 0; i < sizeof(mutations) / sizeof(mutations[0]); ++i) {
        expect_reply(&factory_ble, mutations[i], strlen(mutations[i]), required);
    }
    assert(start_calls == starts_before && set_calls == 3);
    bell_start_result = ESP_OK;
    bell_stop_result = ESP_OK;
    expect_reply(&ble, mutations[0], strlen(mutations[0]), ring_started);
    assert(ringing && last_duration == 3000 && start_calls == starts_before + 1);
    expect_reply(&ble, mutations[1], strlen(mutations[1]), ring_stopped);
    expect_reply(&ble, mutations[2], strlen(mutations[2]),
                 "{\"status\":\"success\",\"cmd\":\"SYNC_RTC\",\"message\":\"DS3231 RTC synchronized to supplied local date/time\"}");
    assert(!ringing && set_calls == 4 && live_allocations == 0);
}

#define JSON_REPLY(status, cmd, message) "{\"status\":\"" status "\",\"cmd\":\"" cmd "\",\"message\":\"" message "\"}"
#define REPLY_WITH_ID(status, cmd, message, id) \
    "{\"status\":\"" status "\",\"cmd\":\"" cmd "\",\"message\":\"" message "\",\"id\":" id "}"
#define LIST_PREFIX "{\"status\":\"success\",\"cmd\":\"GET_SCHEDULES\",\"message\":\"Schedules loaded from ESP32 memory\","

static const char list_active[] = "{\"cmd\":\"GET_SCHEDULES\"}";
static const char list_all[] = "{\"cmd\":\"GET_SCHEDULES\",\"all\":true}";
static const char clear_all[] = "{\"cmd\":\"CLEAR_SCHEDULES\",\"confirm\":true}";
static const char add_weekly[] = "{\"cmd\":\"ADD_SCHEDULE\",\"id\":10,\"type\":\"WEEKLY\",\"days\":[6,1,1,0],\"time\":\"08:15\",\"duration\":3000}";
static const char update_weekly[] = "{\"cmd\":\"UPDATE_SCHEDULE\",\"id\":10,\"enabled\":false,\"time\":null}";
static const char legacy_list[] = "[{\"id\":10,\"name\":\"Bell\",\"type\":\"WEEKLY\",\"days\":[0,1,6],\"time\":\"08:15\",\"duration\":3000,\"enabled\":false}]";
static const char profiles_2[] = "{\"active_profile_id\":2,\"profiles\":[{\"id\":1,\"name\":\"Default\"},{\"id\":2,\"name\":\"Exam\",\"enabled\":true}]}";

static void test_schedule_crud(void)
{
    mock_nvs_init_error = ESP_ERR_NVS_NO_FREE_PAGES;
    assert(bell_storage_init() == ESP_ERR_NVS_NO_FREE_PAGES);
    expect_uart(list_active, JSON_REPLY("error", "GET_SCHEDULES", "Unable to load schedules from flash"));
    rtc_read_result = ESP_OK;
    expect_uart("{\"cmd\":\"GET_TIME\"}", "{\"status\":\"success\",\"cmd\":\"GET_TIME\",\"rtc_ready\":true,\"datetime\":\"2026-12-15T10:56:00\"}");
    mock_nvs_init_error = ESP_OK;
    assert(bell_storage_init() == ESP_OK && bell_profiles_load() == ESP_OK && bell_schedule_load() == ESP_OK);
    assert(mock_nvs_writes == 0 && !mock_nvs_list_exists);
    assert(mock_nvs_profile_writes == 1 && mock_nvs_profile_commits == 1);
    assert(strcmp(mock_nvs_profiles, "{\"active_profile_id\":1,\"profiles\":[{\"id\":1,\"name\":\"Default\",\"description\":\"\",\"enabled\":true}]}") == 0);
    assert(bell_profiles_load() == ESP_OK && mock_nvs_profile_writes == 1);
    expect_uart(list_active, LIST_PREFIX "\"active_profile_id\":1,\"profile_id\":1,\"count\":0,\"schedules\":[]}");

    expect_uart(add_weekly, REPLY_WITH_ID("success", "ADD_SCHEDULE", "Schedule 10 added and saved to flash", "10"));
    expect_uart(add_weekly, REPLY_WITH_ID("error", "ADD_SCHEDULE", "Schedule ID already exists", "10"));
    expect_uart("{\"cmd\":\"ADD_SCHEDULE\",\"id\":10,\"profile_id\":2}",
                REPLY_WITH_ID("error", "ADD_SCHEDULE", "Schedule ID already exists", "10"));
    expect_uart(update_weekly, REPLY_WITH_ID("success", "UPDATE_SCHEDULE", "Schedule 10 updated and saved to flash", "10"));
    expect_uart(update_weekly, REPLY_WITH_ID("success", "UPDATE_SCHEDULE", "Schedule 10 updated and saved to flash", "10"));
    assert(mock_nvs_writes == 2 && mock_nvs_commits == 2);
    static const char weekly[] = "[{\"id\":10,\"profile_id\":1,\"name\":\"Bell\",\"type\":\"WEEKLY\",\"days\":[0,1,6],\"time\":\"08:15\",\"duration\":3000,\"enabled\":false}]";
    assert(strcmp(mock_nvs_list, weekly) == 0);
    assert(bell_schedule_load() == ESP_OK);
    bell_schedule_t item;
    size_t count;
    assert(bell_schedule_count(&count) == ESP_OK && count == 1);
    assert(bell_schedule_get(10, &item) == ESP_OK && item.days_mask == 0x43 && !item.enabled);
    assert(bell_schedule_get(11, &item) == ESP_ERR_NOT_FOUND);
    char expected[512];
    snprintf(expected, sizeof(expected), LIST_PREFIX "\"active_profile_id\":1,\"count\":1,\"schedules\":%s}", weekly);
    expect_uart(list_all, expected);

    expect_uart("{\"cmd\":\"UPDATE_SCHEDULE\",\"id\":10,\"type\":\"DATES\"}",
                REPLY_WITH_ID("error", "UPDATE_SCHEDULE", "DATES needs at least one date", "10"));
    expect_uart("{\"cmd\":\"UPDATE_SCHEDULE\",\"id\":10,\"type\":\"DATES\",\"dates\":[\"2028-02-29\",\"2026-12-15\",\"2028-02-29\"],\"enabled\":true}",
                REPLY_WITH_ID("success", "UPDATE_SCHEDULE", "Schedule 10 updated and saved to flash", "10"));
    assert(bell_schedule_load() == ESP_OK);
    assert(bell_schedule_get(10, &item) == ESP_OK && item.type == BELL_SCHEDULE_DATES && item.enabled &&
           item.days_mask == 0 && item.date_count == 2 && item.dates[0] == 20280229 && item.dates[1] == 20261215);

    expect_uart("{\"cmd\":\"CLEAR_SCHEDULES\",\"confirm\":1}",
                JSON_REPLY("error", "CLEAR_SCHEDULES", "Use confirm:true to erase all schedules"));
    expect_uart("{\"cmd\":\"DELETE_SCHEDULE\",\"id\":10}", REPLY_WITH_ID("success", "DELETE_SCHEDULE", "Schedule 10 deleted from flash", "10"));
    expect_uart("{\"cmd\":\"DELETE_SCHEDULE\",\"id\":10}", REPLY_WITH_ID("error", "DELETE_SCHEDULE", "Schedule ID not found", "10"));
    assert(strcmp(mock_nvs_list, "[]") == 0 && mock_nvs_commits == 4);
    expect_uart(clear_all, JSON_REPLY("success", "CLEAR_SCHEDULES", "All schedules deleted from flash"));
    assert(mock_nvs_commits == 4);
}

static bell_ble_transfer_result_t feed_ble(bell_ble_transfer_t *transfer, const char *bytes, size_t length)
{
    return bell_ble_transfer_receive(transfer, bytes, length, BELL_BLE_SHORT_TX_BYTES, 0, false);
}

static bell_ble_transfer_result_t feed_multipart(bell_ble_transfer_t *transfer, const char *request)
{
    assert(feed_ble(transfer, "@BEGIN", 6).action == BELL_BLE_TRANSFER_NONE);
    size_t length = strlen(request);
    for (size_t offset = 0; offset < length; offset += 20) {
        size_t remaining = length - offset;
        assert(feed_ble(transfer, request + offset, remaining < 20 ? remaining : 20).action == BELL_BLE_TRANSFER_NONE);
    }
    bell_ble_transfer_result_t command = feed_ble(transfer, "@END", 4);
    assert(command.action == BELL_BLE_TRANSFER_COMMAND && command.length == length);
    return command;
}

static void expect_app_list(const char *request, const char *array_key, int expected_count)
{
    static bell_ble_transfer_t transfer;
    static char decoded[BELL_BLE_MAX_RESPONSE_BYTES + 1];
    const size_t limits[] = {20, BELL_BLE_SHORT_TX_BYTES};
    for (size_t i = 0; i < sizeof(limits) / sizeof(limits[0]); ++i) {
        size_t limit = limits[i];
        bell_ble_transfer_result_t command = strlen(request) > limit ? feed_multipart(&transfer, request) :
                                             feed_ble(&transfer, request, strlen(request));
        assert(command.action == BELL_BLE_TRANSFER_COMMAND);
        size_t bytes = 0;
        assert(bell_commands_process(command.bytes, command.length, &ble, transfer.response,
                                     sizeof(transfer.response), &bytes) == ESP_OK);
        char start[24];
        snprintf(start, sizeof(start), "@START:%zu", bytes);
        bell_ble_transfer_result_t frame = bell_ble_transfer_reply(&transfer, bytes, limit, 0);
        assert(frame.action == BELL_BLE_TRANSFER_FRAME && frame.length == strlen(start) &&
               memcmp(frame.bytes, start, frame.length) == 0);
        size_t received = 0;
        for (unsigned sequence = 1; received < bytes; ++sequence) {
            frame = bell_ble_transfer_receive(&transfer, "@NEXT", 5, limit, 0, false);
            char prefix[24];
            size_t prefix_length = (size_t)snprintf(prefix, sizeof(prefix), "@DATA:%u:", sequence);
            assert(frame.action == BELL_BLE_TRANSFER_FRAME && frame.length > prefix_length && frame.length <= limit);
            assert(memcmp(frame.bytes, prefix, prefix_length) == 0 && frame.length - prefix_length <= bytes - received);
            memcpy(decoded + received, frame.bytes + prefix_length, frame.length - prefix_length);
            received += frame.length - prefix_length;
        }
        frame = feed_ble(&transfer, "@NEXT", 5);
        assert(frame.action == BELL_BLE_TRANSFER_DONE && frame.length == 5 && memcmp(frame.bytes, "@DONE", 5) == 0);
        assert(memcmp(decoded, transfer.response, bytes) == 0);
        decoded[received] = '\0';
        cJSON *object = cJSON_Parse(decoded);
        assert(cJSON_IsObject(object));
        const cJSON *status = cJSON_GetObjectItemCaseSensitive(object, "status");
        const cJSON *count = cJSON_GetObjectItemCaseSensitive(object, "count");
        const cJSON *records = cJSON_GetObjectItemCaseSensitive(object, array_key);
        assert(cJSON_IsString(status) && strcmp(status->valuestring, "success") == 0);
        assert(cJSON_IsNumber(count) && count->valuedouble == expected_count);
        assert(cJSON_IsArray(records) && cJSON_GetArraySize(records) == expected_count);
        cJSON_Delete(object);
        assert(live_allocations == 0);
    }
}

static void test_ble_multipart_commands(void)
{
    static bell_ble_transfer_t transfer;
    static const char add[] =
        "{\"cmd\":\"ADD_SCHEDULE\",\"id\":910,\"type\":\"DATES\",\"name\":\"Assembly ☀ @END\","
        "\"dates\":[\"2026-12-15\",\"2026-12-16\",\"2026-12-17\"],\"time\":\"12:15\",\"duration\":3000}";
    bell_schedule_t item;
    unsigned commits_before = mock_nvs_commits;
    assert(feed_ble(&transfer, "@BEGIN", 6).action == BELL_BLE_TRANSFER_NONE);
    assert(feed_ble(&transfer, add, 20).action == BELL_BLE_TRANSFER_NONE);
    bell_ble_transfer_result_t command = feed_ble(&transfer, "@END", 4);
    assert(command.action == BELL_BLE_TRANSFER_COMMAND);
    expect_reply(&ble, command.bytes, command.length, invalid_json);
    assert(mock_nvs_commits == commits_before && bell_schedule_get(910, &item) == ESP_ERR_NOT_FOUND);

    command = feed_multipart(&transfer, add);
    expect_reply(&factory_ble, command.bytes, command.length,
                 JSON_REPLY("error", "SECURITY", "Change default pairing PIN first"));
    assert(mock_nvs_commits == commits_before);
    expect_reply(&ble, command.bytes, command.length,
                 REPLY_WITH_ID("success", "ADD_SCHEDULE", "Schedule 910 added and saved to flash", "910"));
    assert(mock_nvs_commits == commits_before + 1 && bell_schedule_get(910, &item) == ESP_OK);
    assert(item.date_count == 3 && strcmp(item.name, "Assembly ☀ @END") == 0);
    assert(feed_ble(&transfer, "@END", 4).action == BELL_BLE_TRANSFER_FRAME);
    assert(mock_nvs_commits == commits_before + 1);

    size_t length = 0;
    assert(bell_commands_process(list_active, sizeof(list_active) - 1, &ble,
                                 transfer.response, sizeof(transfer.response), &length) == ESP_OK);
    assert(length > BELL_BLE_SHORT_TX_BYTES && strstr(transfer.response, "\"name\":\"Assembly ☀ @END\"") != NULL);
    bell_ble_transfer_result_t start = bell_ble_transfer_reply(&transfer, length, BELL_BLE_SHORT_TX_BYTES, 0);
    assert(start.action == BELL_BLE_TRANSFER_FRAME && memcmp(start.bytes, "@START:", 7) == 0);
    assert(feed_ble(&transfer, "@CANCEL", 7).action == BELL_BLE_TRANSFER_NONE);
    expect_uart("{\"cmd\":\"DELETE_SCHEDULE\",\"id\":910}",
                REPLY_WITH_ID("success", "DELETE_SCHEDULE", "Schedule 910 deleted from flash", "910"));
}

static void test_schedule_profiles(void)
{
    mock_nvs_profiles = profiles_2;
    strcpy(mock_nvs_list, legacy_list);
    assert(bell_profiles_load() == ESP_OK && bell_schedule_load() == ESP_OK);
    expect_uart(list_active, LIST_PREFIX "\"active_profile_id\":2,\"profile_id\":2,\"count\":0,\"schedules\":[]}");
    expect_uart("{\"cmd\":\"GET_SCHEDULES\",\"profile_id\":7}", REPLY_WITH_ID("error", "GET_SCHEDULES", "Profile not found", "7"));
    expect_uart("{\"cmd\":\"GET_SCHEDULES\",\"profile_id\":-1}", JSON_REPLY("error", "GET_SCHEDULES", "Profile not found"));
    expect_uart("{\"cmd\":\"GET_SCHEDULES\",\"all\":true,\"profile_id\":7}",
                LIST_PREFIX "\"active_profile_id\":2,\"count\":1,\"schedules\":[{\"id\":10,\"profile_id\":1,\"name\":\"Bell\",\"type\":\"WEEKLY\",\"days\":[0,1,6],\"time\":\"08:15\",\"duration\":3000,\"enabled\":false}]}");
    assert(strcmp(mock_nvs_list, legacy_list) == 0);
    expect_uart("{\"cmd\":\"ADD_SCHEDULE\",\"id\":2147483647,\"type\":\"DATES\",\"dates\":[\"2026-12-15\"],\"time\":\"23:59\",\"duration\":60000}",
                REPLY_WITH_ID("success", "ADD_SCHEDULE", "Schedule 2147483647 added and saved to flash", "2147483647"));
    assert(bell_schedule_load() == ESP_OK);
    bell_schedule_t item;
    assert(bell_schedule_get(INT32_MAX, &item) == ESP_OK && item.profile_id == 2);
    assert(bell_schedule_get(10, &item) == ESP_OK && item.profile_id == 1);
    expect_uart("{\"cmd\":\"UPDATE_SCHEDULE\",\"id\":10,\"profile_id\":3}", REPLY_WITH_ID("error", "UPDATE_SCHEDULE", "Target profile does not exist", "10"));
    expect_uart("{\"cmd\":\"UPDATE_SCHEDULE\",\"id\":10,\"profile_id\":2}", REPLY_WITH_ID("success", "UPDATE_SCHEDULE", "Schedule 10 updated and saved to flash", "10"));
    expect_uart(clear_all, JSON_REPLY("success", "CLEAR_SCHEDULES", "All schedules deleted from flash"));
    assert(strcmp(mock_nvs_list, "[]") == 0 && mock_nvs_profiles == profiles_2);

    strcpy(mock_nvs_list, "[{\"id\":10,\"profile_id\":42,\"type\":\"WEEKLY\",\"days\":[1],\"time\":\"08:15\",\"duration\":3000}]");
    assert(bell_schedule_load() == ESP_OK);
    assert(bell_schedule_get(10, &item) == ESP_OK && item.profile_id == 42);
    expect_uart(list_all, LIST_PREFIX "\"active_profile_id\":2,\"count\":1,\"schedules\":[{\"id\":10,\"profile_id\":42,\"name\":\"Bell\",\"type\":\"WEEKLY\",\"days\":[1],\"time\":\"08:15\",\"duration\":3000,\"enabled\":true}]}");
    expect_uart("{\"cmd\":\"UPDATE_SCHEDULE\",\"id\":10,\"enabled\":false}",
                REPLY_WITH_ID("error", "UPDATE_SCHEDULE", "Target profile does not exist", "10"));
    expect_uart("{\"cmd\":\"DELETE_SCHEDULE\",\"id\":10}",
                REPLY_WITH_ID("success", "DELETE_SCHEDULE", "Schedule 10 deleted from flash", "10"));
}

static void test_profile_commands(void)
{
    static const char get_profiles[] = "{\"cmd\":\"GET_PROFILES\"}";
    expect_uart(get_profiles, "{\"status\":\"success\",\"cmd\":\"GET_PROFILES\",\"active_profile_id\":2,\"count\":2,"
                "\"profiles\":[{\"id\":1,\"name\":\"Default\",\"description\":\"\",\"enabled\":true,\"schedule_count\":0},"
                "{\"id\":2,\"name\":\"Exam\",\"description\":\"\",\"enabled\":true,\"schedule_count\":0}]}");
    expect_uart("{\"cmd\":\"ADD_PROFILE\",\"id\":3.0,\"name\":\"Evening\"}",
                JSON_REPLY("error", "ADD_PROFILE", "A positive profile id is required"));
    expect_uart("{\"cmd\":\"ADD_PROFILE\",\"id\":3,\"name\":null}",
                REPLY_WITH_ID("error", "ADD_PROFILE", "New profile requires name", "3"));
    expect_uart("{\"cmd\":\"ADD_PROFILE\",\"id\":3,\"name\":\"Evening\",\"description\":false}",
                REPLY_WITH_ID("error", "ADD_PROFILE", "description must be text", "3"));
    expect_uart("{\"cmd\":\"ADD_PROFILE\",\"id\":3,\"name\":\"ééééééééééééa\"}",
                REPLY_WITH_ID("error", "ADD_PROFILE", "Profile name must be 1..24 bytes", "3"));
    expect_uart("{\"cmd\":\"ADD_PROFILE\",\"id\":3,\"name\":\"éééééééééééé\",\"enabled\":false}",
                REPLY_WITH_ID("success", "ADD_PROFILE", "Profile created and saved to flash", "3"));
    expect_uart("{\"cmd\":\"ADD_PROFILE\",\"id\":3,\"name\":\"Duplicate\"}",
                REPLY_WITH_ID("error", "ADD_PROFILE", "Profile ID already exists", "3"));
    expect_uart("{\"cmd\":\"SET_ACTIVE_PROFILE\",\"id\":3}",
                REPLY_WITH_ID("error", "SET_ACTIVE_PROFILE", "Disabled profile cannot be activated", "3"));
    expect_uart("{\"cmd\":\"UPDATE_PROFILE\",\"id\":3,\"name\":\"Evening\",\"description\":\"Late classes\"}",
                REPLY_WITH_ID("success", "UPDATE_PROFILE", "Profile updated and saved to flash", "3"));

    expect_uart("{\"cmd\":\"ADD_SCHEDULE\",\"id\":72,\"profile_id\":3,\"type\":\"WEEKLY\",\"days\":[2],"
                "\"time\":\"09:00\",\"duration\":1000,\"enabled\":false}",
                REPLY_WITH_ID("success", "ADD_SCHEDULE", "Schedule 72 added and saved to flash", "72"));
    expect_uart(get_profiles, "{\"status\":\"success\",\"cmd\":\"GET_PROFILES\",\"active_profile_id\":2,\"count\":3,"
                "\"profiles\":[{\"id\":1,\"name\":\"Default\",\"description\":\"\",\"enabled\":true,\"schedule_count\":0},"
                "{\"id\":2,\"name\":\"Exam\",\"description\":\"\",\"enabled\":true,\"schedule_count\":0},"
                "{\"id\":3,\"name\":\"Evening\",\"description\":\"Late classes\",\"enabled\":false,\"schedule_count\":1}]}");
    expect_uart("{\"cmd\":\"DELETE_PROFILE\",\"id\":3}",
                REPLY_WITH_ID("error", "DELETE_PROFILE", "Profile has schedules; move/delete them before deleting profile", "3"));
    expect_uart("{\"cmd\":\"DELETE_PROFILE\",\"id\":1}",
                REPLY_WITH_ID("error", "DELETE_PROFILE", "Default profile cannot be deleted", "1"));
    expect_uart("{\"cmd\":\"DELETE_PROFILE\",\"id\":2}",
                REPLY_WITH_ID("error", "DELETE_PROFILE", "Switch to another profile first", "2"));
    expect_uart("{\"cmd\":\"UPDATE_PROFILE\",\"id\":2,\"enabled\":false}",
                REPLY_WITH_ID("error", "UPDATE_PROFILE", "Cannot disable the active profile", "2"));
    expect_uart("{\"cmd\":\"UPDATE_PROFILE\",\"id\":3,\"enabled\":1}",
                REPLY_WITH_ID("error", "UPDATE_PROFILE", "enabled must be true or false", "3"));
    expect_uart("{\"cmd\":\"UPDATE_PROFILE\",\"id\":3,\"enabled\":true,\"description\":null}",
                REPLY_WITH_ID("success", "UPDATE_PROFILE", "Profile updated and saved to flash", "3"));

    static const char select_3[] = "{\"cmd\":\"SET_ACTIVE_PROFILE\",\"id\":3}";
    unsigned list_writes = mock_nvs_writes;
    mock_nvs_write_error = ESP_ERR_NVS_NOT_ENOUGH_SPACE;
    expect_uart(select_3, REPLY_WITH_ID("error", "SET_ACTIVE_PROFILE", "Flash save failed: Could not save profiles to flash", "3"));
    assert(bell_profiles_is_active_and_enabled(2));
    mock_nvs_write_error = ESP_OK;
    expect_uart(select_3, REPLY_WITH_ID("success", "SET_ACTIVE_PROFILE", "Active profile changed and saved to flash", "3"));
    unsigned profile_writes = mock_nvs_profile_writes;
    expect_uart(select_3, REPLY_WITH_ID("success", "SET_ACTIVE_PROFILE", "Active profile changed and saved to flash", "3"));
    assert(mock_nvs_profile_writes == profile_writes && mock_nvs_writes == list_writes);
    bell_profile_t profile;
    assert(bell_profiles_load() == ESP_OK && bell_schedule_load() == ESP_OK &&
           bell_profiles_get_active(&profile) == ESP_OK && profile.id == 3 && strcmp(profile.description, "Late classes") == 0);
    expect_uart(list_active, LIST_PREFIX "\"active_profile_id\":3,\"profile_id\":3,\"count\":1,\"schedules\":["
                "{\"id\":72,\"profile_id\":3,\"name\":\"Bell\",\"type\":\"WEEKLY\",\"days\":[2],\"time\":\"09:00\","
                "\"duration\":1000,\"enabled\":false}]}");
    expect_uart("{\"cmd\":\"UPDATE_PROFILE\",\"id\":1,\"enabled\":false}",
                REPLY_WITH_ID("success", "UPDATE_PROFILE", "Profile updated and saved to flash", "1"));
    expect_uart("{\"cmd\":\"SET_ACTIVE_PROFILE\",\"id\":1}",
                REPLY_WITH_ID("error", "SET_ACTIVE_PROFILE", "Disabled profile cannot be activated", "1"));
    expect_uart("{\"cmd\":\"UPDATE_PROFILE\",\"id\":1,\"enabled\":true}",
                REPLY_WITH_ID("success", "UPDATE_PROFILE", "Profile updated and saved to flash", "1"));
    expect_uart("{\"cmd\":\"SET_ACTIVE_PROFILE\",\"id\":2}",
                REPLY_WITH_ID("success", "SET_ACTIVE_PROFILE", "Active profile changed and saved to flash", "2"));
    expect_uart("{\"cmd\":\"UPDATE_SCHEDULE\",\"id\":72,\"profile_id\":1}",
                REPLY_WITH_ID("success", "UPDATE_SCHEDULE", "Schedule 72 updated and saved to flash", "72"));
    expect_uart("{\"cmd\":\"DELETE_PROFILE\",\"id\":3}",
                REPLY_WITH_ID("success", "DELETE_PROFILE", "Profile deleted from flash", "3"));
    expect_uart(select_3, REPLY_WITH_ID("error", "SET_ACTIVE_PROFILE", "Profile not found", "3"));
    expect_uart("{\"cmd\":\"COPY_PROFILE\",\"id\":1}", JSON_REPLY("error", "COPY_PROFILE", "Unknown command"));
    expect_uart(clear_all, JSON_REPLY("success", "CLEAR_SCHEDULES", "All schedules deleted from flash"));
}

typedef struct {
    pthread_barrier_t start;
    cJSON *fields;
    bell_schedule_result_t schedule;
    bell_profiles_result_t profile;
} association_race_t;

static void *add_association(void *arg)
{
    association_race_t *race = arg;
    pthread_barrier_wait(&race->start);
    race->schedule = bell_schedule_add(73, race->fields);
    return NULL;
}

static void *delete_association(void *arg)
{
    association_race_t *race = arg;
    pthread_barrier_wait(&race->start);
    race->profile = bell_profiles_delete(25);
    return NULL;
}

static void test_profile_capacity_and_association_race(void)
{
    expect_uart("{\"cmd\":\"ADD_PROFILE\",\"id\":25,\"name\":\"Concurrent\"}",
                REPLY_WITH_ID("success", "ADD_PROFILE", "Profile created and saved to flash", "25"));
    static const char fields[] = "{\"id\":73,\"profile_id\":25,\"type\":\"WEEKLY\",\"days\":[2],"
                                 "\"time\":\"09:00\",\"duration\":1000}";
    association_race_t race = {.fields = bell_json_parse(fields, sizeof(fields) - 1)};
    pthread_t add, remove;
    assert(race.fields != NULL && pthread_barrier_init(&race.start, NULL, 2) == 0);
    assert(pthread_create(&add, NULL, add_association, &race) == 0);
    assert(pthread_create(&remove, NULL, delete_association, &race) == 0);
    assert(pthread_join(add, NULL) == 0 && pthread_join(remove, NULL) == 0);
    assert(pthread_barrier_destroy(&race.start) == 0);
    cJSON_Delete(race.fields);
    assert((race.profile.error == NULL) != (race.schedule.error == NULL));
    if (race.schedule.error == NULL) {
        assert(strcmp(race.profile.error, "Profile has schedules; move/delete them before deleting profile") == 0);
        assert(bell_schedule_delete(73).error == NULL && bell_profiles_delete(25).error == NULL);
    } else {
        assert(strcmp(race.schedule.error, "Target profile does not exist") == 0);
    }

    char request[160], expected[160];
    for (int id = 3; id <= BELL_MAX_PROFILES; ++id) {
        snprintf(request, sizeof(request), "{\"cmd\":\"ADD_PROFILE\",\"id\":%d,\"name\":\"Bench\"}", id);
        snprintf(expected, sizeof(expected), "{\"status\":\"success\",\"cmd\":\"ADD_PROFILE\","
                 "\"message\":\"Profile created and saved to flash\",\"id\":%d}", id);
        expect_uart(request, expected);
    }
    expect_uart("{\"cmd\":\"ADD_PROFILE\",\"id\":9,\"name\":\"Bench\"}",
                JSON_REPLY("error", "ADD_PROFILE", "Maximum 8 profiles reached"));
    assert(bell_profiles_load() == ESP_OK);
    bell_profiles_snapshot_t profiles;
    assert(bell_profiles_get_all(&profiles) == ESP_OK && profiles.count == BELL_MAX_PROFILES);
    expect_app_list("{\"cmd\":\"GET_PROFILES\"}", "profiles", BELL_MAX_PROFILES);

    char escaped[BELL_PROFILE_DESCRIPTION_BYTES * 6 + 1] = {0};
    for (size_t i = 0; i < BELL_PROFILE_DESCRIPTION_BYTES; ++i) {
        memcpy(escaped + i * 6, "\\u0001", 6);
    }
    char long_request[512], reply[256];
    size_t reply_length;
    bool exceeded = false;
    for (int id = 1; id <= BELL_MAX_PROFILES; ++id) {
        unsigned before = mock_nvs_profile_writes;
        snprintf(long_request, sizeof(long_request),
                 "{\"cmd\":\"UPDATE_PROFILE\",\"id\":%d,\"description\":\"%s\"}", id, escaped);
        assert(bell_commands_process(long_request, strlen(long_request), &uart, reply, sizeof(reply),
                                     &reply_length) == ESP_OK);
        assert(strlen(reply) == reply_length && live_allocations == 0);
        if (strstr(reply, "Profiles JSON exceeds 3000 bytes") != NULL) {
            bell_profile_t profile;
            assert(mock_nvs_profile_writes == before && bell_profiles_get(id, &profile) == ESP_OK &&
                   profile.description[0] == '\0');
            exceeded = true;
            break;
        }
        assert(strstr(reply, "\"status\":\"success\"") != NULL);
    }
    assert(exceeded && bell_profiles_load() == ESP_OK);
}

static void test_corrupt_profile_storage(void)
{
    static const char disabled_active[] = "{\"active_profile_id\":2,\"profiles\":["
                                         "{\"id\":1,\"name\":\"Default\"},{\"id\":2,\"name\":\"Exam\",\"enabled\":false}]}";
    unsigned before = mock_nvs_profile_writes;
    mock_nvs_profile_read_error = ESP_ERR_NVS_TYPE_MISMATCH;
    assert(bell_profiles_load() == ESP_ERR_NVS_TYPE_MISMATCH);
    mock_nvs_profile_read_error = ESP_OK;
    mock_nvs_profiles = disabled_active;
    assert(bell_profiles_load() == ESP_ERR_INVALID_RESPONSE && !bell_profiles_is_active_and_enabled(2));
    expect_uart("{\"cmd\":\"GET_PROFILES\"}", JSON_REPLY("error", "GET_PROFILES", "Unable to load profiles from flash"));
    expect_uart("{\"cmd\":\"SET_ACTIVE_PROFILE\",\"id\":1}",
                REPLY_WITH_ID("error", "SET_ACTIVE_PROFILE", "Unable to load profiles from flash", "1"));
    assert(mock_nvs_profiles == disabled_active && mock_nvs_profile_writes == before);

    unsigned list_writes = mock_nvs_writes;
    mock_nvs_profiles = NULL;
    strcpy(mock_nvs_list, legacy_list);
    assert(bell_profiles_load() == ESP_OK && bell_schedule_load() == ESP_OK);
    bell_schedule_t schedule;
    assert(bell_schedule_get(10, &schedule) == ESP_OK && schedule.profile_id == 1);
    assert(mock_nvs_profile_writes == before + 1 && mock_nvs_writes == list_writes &&
           strcmp(mock_nvs_list, legacy_list) == 0);
    mock_nvs_profiles = profiles_2;
    strcpy(mock_nvs_list, "[]");
    assert(bell_profiles_load() == ESP_OK && bell_schedule_load() == ESP_OK);
}

static void test_holiday_commands(void)
{
    static bell_ble_transfer_t transfer;
    static const char list[] = "{\"cmd\":\"GET_HOLIDAYS\"}";
    static const char add[] = "{\"cmd\":\"ADD_HOLIDAY\",\"id\":7,\"name\":\"Festival\",\"type\":\"HOLIDAY\","
                              "\"dates\":[\"2026-12-15\",\"2028-02-29\",\"2026-12-15\"]}";
    static const char vacation[] = "{\"cmd\":\"ADD_HOLIDAY\",\"id\":8,\"name\":\"Winter\",\"type\":\"VACATION\","
                                   "\"start_date\":\"2026-12-15\",\"end_date\":\"2027-01-05\"}";
    static const char clear[] = "{\"cmd\":\"CLEAR_HOLIDAYS\",\"confirm\":true}";
    unsigned schedules = mock_nvs_writes, profiles = mock_nvs_profile_writes;
    assert(bell_holidays_check_date(20261215) == BELL_HOLIDAYS_UNAVAILABLE);
    expect_uart(list, JSON_REPLY("error", "GET_HOLIDAYS", "Unable to load holidays from flash"));
    assert(bell_holidays_load() == ESP_OK && mock_nvs_holiday_writes == 0);
    expect_uart(list, "{\"status\":\"success\",\"cmd\":\"GET_HOLIDAYS\",\"count\":0,\"holidays\":[]}");
    bell_ble_transfer_result_t command = feed_multipart(&transfer, add);
    expect_reply(&ble, command.bytes, command.length,
                 REPLY_WITH_ID("success", "ADD_HOLIDAY", "Holiday/vacation added and saved to flash", "7"));
    expect_uart(add, REPLY_WITH_ID("error", "ADD_HOLIDAY", "Holiday ID already exists", "7"));
    expect_uart(vacation, REPLY_WITH_ID("success", "ADD_HOLIDAY", "Holiday/vacation added and saved to flash", "8"));
    assert(bell_holidays_load() == ESP_OK && mock_nvs_holiday_writes == 2 && mock_nvs_holiday_commits == 2);
    expect_uart(list, "{\"status\":\"success\",\"cmd\":\"GET_HOLIDAYS\",\"count\":2,\"holidays\":["
                "{\"id\":7,\"name\":\"Festival\",\"type\":\"HOLIDAY\",\"dates\":[\"2026-12-15\",\"2028-02-29\"],\"enabled\":true},"
                "{\"id\":8,\"name\":\"Winter\",\"type\":\"VACATION\",\"start_date\":\"2026-12-15\","
                "\"end_date\":\"2027-01-05\",\"enabled\":true}]}");
    assert(bell_holidays_check_date(20261214) == BELL_HOLIDAYS_ALLOWED);
    assert(bell_holidays_check_date(20261215) == BELL_HOLIDAYS_BLOCKED_HOLIDAY);
    assert(bell_holidays_check_date(20270101) == BELL_HOLIDAYS_BLOCKED_VACATION);
    assert(bell_holidays_check_date(20270105) == BELL_HOLIDAYS_BLOCKED_VACATION);
    assert(bell_holidays_check_date(20270106) == BELL_HOLIDAYS_ALLOWED);
    assert(bell_holidays_check_date(20280229) == BELL_HOLIDAYS_BLOCKED_HOLIDAY);
    assert(bell_holidays_check_date(20270229) == BELL_HOLIDAYS_UNAVAILABLE);

    static const char disable[] = "{\"cmd\":\"UPDATE_HOLIDAY\",\"id\":7,\"enabled\":false}";
    expect_uart(disable, REPLY_WITH_ID("success", "UPDATE_HOLIDAY", "Holiday/vacation updated and saved to flash", "7"));
    expect_uart(disable, REPLY_WITH_ID("success", "UPDATE_HOLIDAY", "Holiday/vacation updated and saved to flash", "7"));
    assert(mock_nvs_holiday_writes == 3);
    assert(bell_holidays_check_date(20261215) == BELL_HOLIDAYS_BLOCKED_VACATION);
    assert(bell_holidays_check_date(20280229) == BELL_HOLIDAYS_ALLOWED);

    expect_uart("{\"cmd\":\"UPDATE_HOLIDAY\",\"id\":7,\"type\":\"VACATION\",\"start_date\":\"2028-02-29\"}",
                REPLY_WITH_ID("error", "UPDATE_HOLIDAY", "VACATION needs valid start_date <= end_date", "7"));
    expect_uart("{\"cmd\":\"UPDATE_HOLIDAY\",\"id\":7,\"type\":\"VACATION\",\"start_date\":\"2028-02-29\","
                "\"end_date\":\"2028-02-29\",\"enabled\":true}",
                REPLY_WITH_ID("success", "UPDATE_HOLIDAY", "Holiday/vacation updated and saved to flash", "7"));
    bell_holiday_t holiday;
    assert(bell_holidays_get(7, &holiday) == ESP_OK && holiday.date_count == 0 && holiday.type == BELL_VACATION);
    assert(bell_holidays_check_date(20280228) == BELL_HOLIDAYS_ALLOWED &&
           bell_holidays_check_date(20280229) == BELL_HOLIDAYS_BLOCKED_VACATION &&
           bell_holidays_check_date(20280301) == BELL_HOLIDAYS_ALLOWED);
    expect_uart("{\"cmd\":\"UPDATE_HOLIDAY\",\"id\":7,\"type\":\"HOLIDAY\"}",
                REPLY_WITH_ID("error", "UPDATE_HOLIDAY", "HOLIDAY needs at least one date", "7"));
    expect_uart("{\"cmd\":\"UPDATE_HOLIDAY\",\"id\":7,\"type\":\"HOLIDAY\",\"dates\":[\"2028-02-29\"]}",
                REPLY_WITH_ID("success", "UPDATE_HOLIDAY", "Holiday/vacation updated and saved to flash", "7"));
    assert(bell_holidays_get(7, &holiday) == ESP_OK && holiday.start_date == 0 && holiday.end_date == 0);
    expect_uart("{\"cmd\":\"DELETE_HOLIDAY\",\"id\":7}",
                REPLY_WITH_ID("success", "DELETE_HOLIDAY", "Holiday/vacation deleted from flash", "7"));
    expect_uart("{\"cmd\":\"DELETE_HOLIDAY\",\"id\":7}",
                REPLY_WITH_ID("error", "DELETE_HOLIDAY", "Holiday not found", "7"));
    expect_uart("{\"cmd\":\"CLEAR_HOLIDAYS\",\"confirm\":false}",
                JSON_REPLY("error", "CLEAR_HOLIDAYS", "Use confirm:true to clear all holidays"));
    expect_uart(clear, JSON_REPLY("success", "CLEAR_HOLIDAYS", "All holidays deleted from flash"));
    assert(bell_holidays_load() == ESP_OK && strcmp(mock_nvs_holidays, "[]") == 0);
    assert(schedules == mock_nvs_writes && profiles == mock_nvs_profile_writes);
}

static void test_holiday_validation_and_storage(void)
{
    expect_uart("{\"cmd\":\"ADD_HOLIDAY\",\"id\":7.0}", JSON_REPLY("error", "ADD_HOLIDAY", "A positive holiday id is required"));
    expect_uart("{\"cmd\":\"ADD_HOLIDAY\",\"id\":7,\"type\":\"HOLIDAY\"}",
                REPLY_WITH_ID("error", "ADD_HOLIDAY", "New holiday needs positive id, name and type", "7"));
    expect_uart("{\"cmd\":\"ADD_HOLIDAY\",\"id\":7,\"name\":\"ééééééééééééa\",\"type\":\"HOLIDAY\"}",
                REPLY_WITH_ID("error", "ADD_HOLIDAY", "Holiday name must be 1..24 bytes", "7"));
    expect_uart("{\"cmd\":\"ADD_HOLIDAY\",\"id\":7,\"name\":\"Test\",\"type\":\"HOLIDAY\",\"enabled\":1}",
                REPLY_WITH_ID("error", "ADD_HOLIDAY", "enabled must be boolean", "7"));
    expect_uart("{\"cmd\":\"ADD_HOLIDAY\",\"id\":7,\"name\":\"Test\",\"type\":\"HOLIDAY\","
                "\"start_date\":\"2026-12-15\"}",
                REPLY_WITH_ID("error", "ADD_HOLIDAY", "HOLIDAY requires dates, not start_date/end_date", "7"));
    expect_uart("{\"cmd\":\"ADD_HOLIDAY\",\"id\":7,\"name\":\"Test\",\"type\":\"HOLIDAY\",\"dates\":[\"2027-02-29\"]}",
                REPLY_WITH_ID("error", "ADD_HOLIDAY", "Invalid date; use YYYY-MM-DD (2000..2099)", "7"));
    expect_uart("{\"cmd\":\"ADD_HOLIDAY\",\"id\":7,\"name\":\"Test\",\"type\":\"HOLIDAY\","
                "\"dates\":[\"2026-01-01\",\"2026-01-02\",\"2026-01-03\",\"2026-01-04\",\"2026-01-05\","
                "\"2026-01-06\",\"2026-01-07\",\"2026-01-08\",\"2026-01-09\",\"2026-01-10\",\"2026-01-11\"]}",
                REPLY_WITH_ID("error", "ADD_HOLIDAY", "Maximum 10 dates per holiday", "7"));
    expect_uart("{\"cmd\":\"ADD_HOLIDAY\",\"id\":7,\"name\":\"Test\",\"type\":\"VACATION\","
                "\"start_date\":\"2026-12-15\",\"end_date\":\"2026-12-14\"}",
                REPLY_WITH_ID("error", "ADD_HOLIDAY", "VACATION needs valid start_date <= end_date", "7"));
    expect_uart("{\"cmd\":\"ADD_HOLIDAY\",\"id\":7,\"name\":\"Test\",\"type\":\"VACATION\",\"start_date\":20261215}",
                REPLY_WITH_ID("error", "ADD_HOLIDAY", "Invalid start_date YYYY-MM-DD", "7"));

    char request[512], response[256], expected[160];
    for (int id = 1; id <= BELL_MAX_HOLIDAYS; ++id) {
        snprintf(request, sizeof(request), "{\"cmd\":\"ADD_HOLIDAY\",\"id\":%d,\"name\":\"Test\","
                 "\"type\":\"HOLIDAY\",\"dates\":[\"2026-12-15\"]}", id);
        snprintf(expected, sizeof(expected), "{\"status\":\"success\",\"cmd\":\"ADD_HOLIDAY\","
                 "\"message\":\"Holiday/vacation added and saved to flash\",\"id\":%d}", id);
        expect_uart(request, expected);
    }
    expect_uart("{\"cmd\":\"ADD_HOLIDAY\",\"id\":21}",
                JSON_REPLY("error", "ADD_HOLIDAY", "Maximum 20 holiday records reached"));
    bool oversized = false;
    for (int id = 1; id <= BELL_MAX_HOLIDAYS; ++id) {
        unsigned before = mock_nvs_holiday_writes;
        snprintf(request, sizeof(request), "{\"cmd\":\"UPDATE_HOLIDAY\",\"id\":%d,\"dates\":["
                 "\"2026-01-01\",\"2026-01-02\",\"2026-01-03\",\"2026-01-04\",\"2026-01-05\","
                 "\"2026-01-06\",\"2026-01-07\",\"2026-01-08\",\"2026-01-09\",\"2026-01-10\"]}", id);
        size_t length;
        assert(bell_commands_process(request, strlen(request), &uart, response, sizeof(response), &length) == ESP_OK);
        assert(live_allocations == 0 && strlen(response) == length);
        if (strstr(response, "Flash save failed: Holiday JSON exceeds 3500 bytes") != NULL) {
            bell_holiday_t holiday;
            assert(mock_nvs_holiday_writes == before && bell_holidays_get(id, &holiday) == ESP_OK &&
                   holiday.date_count == 1 && holiday.dates[0] == 20261215);
            oversized = true;
            break;
        }
        assert(strstr(response, "\"status\":\"success\"") != NULL);
    }
    assert(oversized && bell_holidays_load() == ESP_OK);
    expect_app_list("{\"cmd\":\"GET_HOLIDAYS\"}", "holidays", BELL_MAX_HOLIDAYS);

    static const char corrupt[] = "[{\"id\":7,\"type\":\"HOLIDAY\",\"name\":\"Bad\",\"dates\":[\"2026-02-30\"]}]";
    unsigned before = mock_nvs_holiday_writes;
    mock_nvs_holidays = corrupt;
    assert(bell_holidays_load() == ESP_ERR_INVALID_RESPONSE && !bell_holidays_ready());
    expect_uart("{\"cmd\":\"CLEAR_HOLIDAYS\",\"confirm\":true}",
                JSON_REPLY("error", "CLEAR_HOLIDAYS", "Unable to load holidays from flash"));
    assert(mock_nvs_holidays == corrupt && mock_nvs_holiday_writes == before);
    mock_nvs_holiday_read_error = ESP_ERR_NVS_TYPE_MISMATCH;
    assert(bell_holidays_load() == ESP_ERR_NVS_TYPE_MISMATCH && !bell_holidays_ready());
    mock_nvs_holiday_read_error = ESP_OK;
    mock_nvs_holidays = "[]";
    assert(bell_holidays_load() == ESP_OK);
    mock_nvs_write_error = ESP_ERR_NVS_NOT_ENOUGH_SPACE;
    expect_uart("{\"cmd\":\"ADD_HOLIDAY\",\"id\":7,\"name\":\"Test\",\"type\":\"HOLIDAY\",\"dates\":[\"2026-12-15\"]}",
                REPLY_WITH_ID("error", "ADD_HOLIDAY", "Flash save failed: Failed writing holidays to flash", "7"));
    mock_nvs_write_error = ESP_OK;
    assert(bell_holidays_check_date(20261215) == BELL_HOLIDAYS_ALLOWED);

    before = mock_nvs_holiday_writes;
    mock_nvs_holiday_read_error = ESP_ERR_NVS_NOT_FOUND;
    assert(bell_holidays_load() == ESP_ERR_INVALID_RESPONSE && !bell_holidays_ready());
    assert(bell_holidays_check_date(20261215) == BELL_HOLIDAYS_UNAVAILABLE && mock_nvs_holiday_writes == before);
    mock_nvs_holiday_read_error = ESP_OK;
    mock_nvs_holidays = NULL;
    assert(bell_holidays_load() == ESP_ERR_INVALID_STATE);
}

static void test_schedule_validation_and_capacity(void)
{
    unsigned before = mock_nvs_writes;
    expect_uart("{\"cmd\":\"GET_SCHEDULES\",\"all\":1}", JSON_REPLY("error", "GET_SCHEDULES", "all must be boolean"));
    expect_uart("{\"cmd\":\"GET_SCHEDULES\",\"profile_id\":2.0}", JSON_REPLY("error", "GET_SCHEDULES", "profile_id must be integer"));
    expect_uart("{\"cmd\":\"ENABLE_SCHEDULE\",\"id\":10}", JSON_REPLY("error", "ENABLE_SCHEDULE", "Unknown command"));
    expect_uart("{\"cmd\":\"ADD_SCHEDULE\",\"id\":2147483648}", JSON_REPLY("error", "ADD_SCHEDULE", "A positive id is required"));
    expect_uart("{\"cmd\":\"ADD_SCHEDULE\",\"id\":1.0}", JSON_REPLY("error", "ADD_SCHEDULE", "A positive id is required"));
    expect_uart("{\"cmd\":\"ADD_SCHEDULE\",\"id\":10}", REPLY_WITH_ID("error", "ADD_SCHEDULE", "new schedule needs type, time, duration, and id", "10"));
    expect_uart("{\"cmd\":\"ADD_SCHEDULE\",\"id\":10,\"type\":\"WEEKLY\",\"time\":\"08:00\",\"duration\":3000,\"days\":[0,1e0]}",
                REPLY_WITH_ID("error", "ADD_SCHEDULE", "days must contain numbers 0..6 (Sun..Sat)", "10"));
    expect_uart("{\"cmd\":\"ADD_SCHEDULE\",\"id\":10,\"type\":\"DATES\",\"time\":\"08:00\",\"duration\":3000,\"dates\":[\"2027-02-29\"]}",
                REPLY_WITH_ID("error", "ADD_SCHEDULE", "dates must be valid YYYY-MM-DD values (2000..2099)", "10"));
    expect_uart("{\"cmd\":\"ADD_SCHEDULE\",\"id\":10,\"type\":\"DATES\",\"time\":\"08:00\",\"duration\":3000,"
                "\"dates\":[\"2026-12-01\",\"2026-12-02\",\"2026-12-03\",\"2026-12-04\",\"2026-12-05\",\"2026-12-06\","
                "\"2026-12-07\",\"2026-12-08\",\"2026-12-09\",\"2026-12-10\",\"2026-12-11\"]}",
                REPLY_WITH_ID("error", "ADD_SCHEDULE", "too many dates in one schedule (max 10)", "10"));
    expect_uart("{\"cmd\":\"ADD_SCHEDULE\",\"id\":10,\"type\":\"WEEKLY\",\"time\":\"24:00\",\"duration\":3000,\"days\":[1]}",
                REPLY_WITH_ID("error", "ADD_SCHEDULE", "time must be HH:MM (24-hour format)", "10"));
    expect_uart("{\"cmd\":\"ADD_SCHEDULE\",\"id\":10,\"type\":\"WEEKLY\",\"time\":\"10:00\",\"duration\":999,\"days\":[1]}",
                REPLY_WITH_ID("error", "ADD_SCHEDULE", "duration must be 1000..60000 milliseconds", "10"));
    expect_uart("{\"cmd\":\"ADD_SCHEDULE\",\"id\":10,\"type\":\"WEEKLY\",\"time\":\"10:00\",\"duration\":1000,\"days\":[1],\"enabled\":1}",
                REPLY_WITH_ID("error", "ADD_SCHEDULE", "enabled must be true or false", "10"));
    assert(mock_nvs_writes == before);

    char request[512], response[BELL_UART_MAX_RESPONSE_BYTES + 1], expected[192];
    size_t length;
    for (unsigned id = 1; id <= BELL_MAX_SCHEDULES; ++id) {
        snprintf(request, sizeof(request), "{\"cmd\":\"ADD_SCHEDULE\",\"id\":%u,\"type\":\"WEEKLY\",\"time\":\"08:00\",\"duration\":1000,\"days\":[0,1,2,3,4,5,6]}", id);
        snprintf(expected, sizeof(expected), "{\"status\":\"success\",\"cmd\":\"ADD_SCHEDULE\",\"message\":\"Schedule %u added and saved to flash\",\"id\":%u}", id, id);
        expect_uart(request, expected);
    }
    expect_uart("{\"cmd\":\"ADD_SCHEDULE\",\"id\":21}", JSON_REPLY("error", "ADD_SCHEDULE", "Maximum 20 schedules reached"));
    assert(bell_schedule_load() == ESP_OK);
    assert(bell_commands_process(list_all, strlen(list_all), &uart, response, sizeof(response), &length) == ESP_OK &&
           length > 1280 && strstr(response, "\"count\":20,\"schedules\":[") && live_allocations == 0);

    static const char date_array[] = "[\"2026-12-01\",\"2026-12-02\",\"2026-12-03\",\"2026-12-04\",\"2026-12-05\",\"2026-12-06\",\"2026-12-07\",\"2026-12-08\",\"2026-12-09\",\"2026-12-10\"]";
    bool exceeded = false;
    for (unsigned id = 1; id <= BELL_MAX_SCHEDULES; ++id) {
        snprintf(request, sizeof(request), "{\"cmd\":\"UPDATE_SCHEDULE\",\"id\":%u,\"type\":\"DATES\",\"dates\":%s}", id, date_array);
        before = mock_nvs_writes;
        assert(bell_commands_process(request, strlen(request), &uart, response, sizeof(response), &length) == ESP_OK);
        assert(live_allocations == 0);
        if (strstr(response, "\"status\":\"error\"") != NULL) {
            snprintf(expected, sizeof(expected), "{\"status\":\"error\",\"cmd\":\"UPDATE_SCHEDULE\",\"message\":\"Unable to save changes to flash: schedule JSON exceeds 3500 bytes; delete some schedules/dates\",\"id\":%u}", id);
            assert(strcmp(response, expected) == 0 && mock_nvs_writes == before);
            bell_schedule_t item;
            assert(bell_schedule_get(id, &item) == ESP_OK && item.type == BELL_SCHEDULE_WEEKLY);
            exceeded = true;
            break;
        }
        assert(mock_nvs_writes == before + 1);
    }
    assert(exceeded);
    assert(bell_schedule_load() == ESP_OK);
    expect_uart(clear_all, JSON_REPLY("success", "CLEAR_SCHEDULES", "All schedules deleted from flash"));

    // Older or partially specified records can expand when listed with V1.8 defaults.
    char *next = mock_nvs_list;
    *next++ = '[';
    for (unsigned id = 1; id <= BELL_MAX_SCHEDULES; ++id) {
        next += sprintf(next, "%s{\"id\":%u,\"type\":\"DATES\",\"time\":\"08:00\",\"duration\":1000,"
                        "\"dates\":[\"2026-12-01\",\"2026-12-02\",\"2026-12-03\",\"2026-12-04\",\"2026-12-05\","
                        "\"2026-12-06\",\"2026-12-07\"]}", id == 1 ? "" : ",", id);
    }
    strcpy(next, "]");
    assert(strlen(mock_nvs_list) <= BELL_SCHEDULE_JSON_MAX_BYTES && bell_schedule_load() == ESP_OK);
    assert(bell_commands_process(list_all, strlen(list_all), &uart, response, sizeof(response), &length) == ESP_OK &&
           length > 4096 && strstr(response, "\"count\":20,\"schedules\":[") && live_allocations == 0);
    expect_app_list(list_all, "schedules", BELL_MAX_SCHEDULES);
    expect_uart(clear_all, JSON_REPLY("success", "CLEAR_SCHEDULES", "All schedules deleted from flash"));
}

static void test_schedule_protection(void)
{
    static const char corrupt[] = "[{\"id\":10}]";
    strcpy(mock_nvs_list, corrupt);
    unsigned before = mock_nvs_writes;
    assert(bell_schedule_load() == ESP_ERR_INVALID_RESPONSE);
    expect_uart(list_all, JSON_REPLY("error", "GET_SCHEDULES", "Unable to load schedules from flash"));
    expect_uart(clear_all, JSON_REPLY("error", "CLEAR_SCHEDULES", "Unable to load schedules from flash"));
    assert(strcmp(mock_nvs_list, corrupt) == 0 && mock_nvs_writes == before);
    size_t entry_length = sizeof(legacy_list) - 3;
    snprintf(mock_nvs_list, sizeof(mock_nvs_list), "[%.*s,%.*s]", (int)entry_length, legacy_list + 1,
             (int)entry_length, legacy_list + 1);
    assert(bell_schedule_load() == ESP_ERR_INVALID_RESPONSE);
    assert(mock_nvs_writes == before);
    memset(mock_nvs_list, ' ', BELL_SCHEDULE_JSON_MAX_BYTES + 1);
    mock_nvs_list[BELL_SCHEDULE_JSON_MAX_BYTES + 1] = '\0';
    assert(bell_schedule_load() == ESP_ERR_NVS_INVALID_LENGTH);
    assert(mock_nvs_writes == before);
    strcpy(mock_nvs_list, "[]");
    mock_nvs_read_error = ESP_ERR_NVS_TYPE_MISMATCH;
    assert(bell_schedule_load() == ESP_ERR_NVS_TYPE_MISMATCH);
    expect_uart(add_weekly, JSON_REPLY("error", "ADD_SCHEDULE", "Unable to load schedules from flash"));
    mock_nvs_read_error = ESP_OK;
    mock_nvs_profiles = "{\"active_profile_id\":2,\"profiles\":[{\"id\":1,\"name\":\"Default\"}]}";
    assert(bell_profiles_load() == ESP_ERR_INVALID_RESPONSE && bell_schedule_load() == ESP_ERR_INVALID_STATE);
    expect_uart(clear_all, JSON_REPLY("error", "CLEAR_SCHEDULES", "Unable to load schedules from flash"));
    assert(mock_nvs_writes == before);
    mock_nvs_profiles = profiles_2;
    assert(bell_profiles_load() == ESP_OK && bell_schedule_load() == ESP_OK);

    mock_nvs_open_write_error = ESP_FAIL;
    expect_uart(add_weekly, REPLY_WITH_ID("error", "ADD_SCHEDULE", "Unable to save changes to flash: cannot open ESP32 flash storage", "10"));
    assert(mock_nvs_writes == before);
    mock_nvs_open_write_error = ESP_OK;
    mock_nvs_write_error = ESP_ERR_NVS_NOT_ENOUGH_SPACE;
    expect_uart(add_weekly, REPLY_WITH_ID("error", "ADD_SCHEDULE", "Unable to save changes to flash: NVS write failed; old schedules kept in RAM", "10"));
    expect_uart(list_active, LIST_PREFIX "\"active_profile_id\":2,\"profile_id\":2,\"count\":0,\"schedules\":[]}");
    mock_nvs_write_error = ESP_OK;

    for (size_t budget = 0; budget < 100; ++budget) {
        allocation_budget = budget;
        char response[256];
        size_t length;
        before = mock_nvs_writes;
        assert(bell_commands_process(add_weekly, strlen(add_weekly), &uart, response, sizeof(response), &length) == ESP_OK);
        assert(live_allocations == 0);
        if (mock_nvs_writes != before) {
            assert(strcmp(response, REPLY_WITH_ID("success", "ADD_SCHEDULE", "Schedule 10 added and saved to flash", "10")) == 0);
            break;
        }
        assert(strcmp(response, invalid_json) == 0 || strcmp(response, REPLY_WITH_ID("error", "ADD_SCHEDULE",
               "Unable to save changes to flash: not enough RAM to serialize schedules", "10")) == 0);
    }
    allocation_budget = SIZE_MAX;
    bell_schedule_t item;
    assert(bell_schedule_get(10, &item) == ESP_OK && item.enabled);

    mock_nvs_commit_error = ESP_FAIL;
    before = mock_nvs_writes;
    expect_uart(update_weekly, REPLY_WITH_ID("error", "UPDATE_SCHEDULE", "Unable to save changes to flash: NVS write failed; old schedules kept in RAM", "10"));
    assert(mock_nvs_writes == before + 1 && bell_schedule_get(10, &item) == ESP_OK && item.enabled);
    mock_nvs_commit_error = ESP_OK;
    expect_uart(update_weekly, REPLY_WITH_ID("error", "UPDATE_SCHEDULE", "Unable to save changes to flash: NVS write failed; old schedules kept in RAM", "10"));
    assert(mock_nvs_writes == before + 1 && bell_schedule_load() == ESP_ERR_INVALID_STATE);
}

static void test_pin_change_command(void)
{
    static bell_ble_transfer_t transfer;
    mock_nvs_pairpin = (mock_nvs_scalar_t){NVS_TYPE_U32, BELL_SECURITY_LEGACY_FACTORY_PIN};
    mock_nvs_needchg = (mock_nvs_scalar_t){NVS_TYPE_U8, 1};
    assert(bell_security_init() == ESP_OK && bell_security_is_ready() && bell_security_pin_change_required());
    const unsigned commits = mock_nvs_security_commits;
    const char *current_pin = "123456";

    const char *new_pin = strcmp(BELL_SECURITY_FACTORY_PIN_TEXT, "000042") == 0 ? "000043" : "000042";
    char request[96];
    int request_length = snprintf(request, sizeof(request),
                                  "{\"cmd\":\"CHANGE_PIN\",\"current_pin\":\"%s\",\"new_pin\":\"%s\"}", current_pin, new_pin);
    assert(request_length > 0 && (size_t)request_length < sizeof(request));
    static const char reply[] = "{\"status\":\"success\",\"cmd\":\"CHANGE_PIN\",\"message\":\"PIN staged; rebooting\"}";
    const bell_command_context_t unauthed = {.transport = BELL_TRANSPORT_BLE};
    size_t length = 1;
    assert(bell_commands_process(request, (size_t)request_length, &unauthed,
                                 transfer.response, sizeof(transfer.response), &length) == ESP_ERR_INVALID_STATE);
    assert(length == 0);
    expect_uart(request, JSON_REPLY("error", "CHANGE_PIN", "Unknown command"));
    static const char bad[] = "{\"cmd\":\"CHANGE_PIN\",\"current_pin\":123456,\"new_pin\":\"000042\"}";
    expect_reply(&factory_ble, bad, sizeof(bad) - 1, JSON_REPLY("error", "CHANGE_PIN", "Use 6-digit PIN strings"));
    static const char duplicate[] =
        "{\"cmd\":\"CHANGE_PIN\",\"current_pin\":\"000111\",\"current_pin\":\"123456\",\"new_pin\":\"000042\"}";
    expect_reply(&factory_ble, duplicate, sizeof(duplicate) - 1,
                 JSON_REPLY("error", "CHANGE_PIN", "Use 6-digit PIN strings"));
    char wrong[sizeof(request)];
    int wrong_length = snprintf(wrong, sizeof(wrong), "{\"cmd\":\"CHANGE_PIN\",\"current_pin\":\"%s\",\"new_pin\":\"%s\"}",
                                strcmp(current_pin, "123455") == 0 ? "123454" : "123455", new_pin);
    assert(wrong_length > 0 && (size_t)wrong_length < sizeof(wrong));
    expect_reply(&factory_ble, wrong, (size_t)wrong_length, JSON_REPLY("error", "CHANGE_PIN", "Current PIN incorrect"));
    assert(mock_nvs_pending.type == NVS_TYPE_ANY && mock_nvs_security_commits == commits);

    bell_ble_transfer_result_t command = feed_multipart(&transfer, request);
    assert(bell_commands_process(command.bytes, command.length, &factory_ble,
                                 transfer.response, sizeof(transfer.response), &length) == ESP_OK);
    assert(length == sizeof(reply) - 1 && strcmp(transfer.response, reply) == 0);
    assert(mock_nvs_pending.type == NVS_TYPE_U32 && mock_nvs_pending.value == strtoul(new_pin, NULL, 10));
    assert(mock_nvs_pairpin.value == strtoul(current_pin, NULL, 10) && mock_nvs_needchg.value == 1);
    assert(bell_security_restart_pending() && !bell_security_restart_due(100));

    bell_ble_transfer_result_t frame = bell_ble_transfer_reply(&transfer, length, BELL_BLE_SHORT_TX_BYTES, 100);
    assert(frame.action == BELL_BLE_TRANSFER_FRAME && frame.bytes == transfer.response);
    bell_security_pin_reply_ready(true, 100);
    assert(!bell_security_restart_due(6099) && bell_security_restart_due(6100));
}

static void test_json_parse_stress(void)
{
    static const char reply[] = "{\"status\":\"success\",\"cmd\":\"GET_TIME\",\"rtc_ready\":true,"
                                "\"datetime\":\"2026-12-15T10:56:00\"}";
    static const uint32_t seed = 123456789;
    uint32_t value = seed;
    unsigned accepted = 0, rejected = 0;
    for (unsigned i = 0; i < 10000; ++i) {
        char request[160];
        value = value * UINT32_C(1664525) + UINT32_C(1013904223);
        bool valid = (value >> 30) != 0;
        snprintf(request, sizeof(request), "{\"cmd\":\"GET_TIME\",\"memo\":\"परीक्षा %u\"%s",
                 (unsigned)value, valid ? "}" : "");
        expect_uart(request, valid ? reply : invalid_json);
        accepted += valid;
        rejected += !valid;
    }
    assert(!start_calls && !set_calls && !mock_nvs_writes && live_allocations == 0);
    printf("METRIC {\"json_iterations\":10000,\"json_valid\":%u,\"json_expected_rejections\":%u,\"json_seed\":%u}\n",
           accepted, rejected, (unsigned)seed);
}

typedef struct {
    const char *request;
    const char *reply;
} exchange_t;

static void test_storage_mutation_stress(void)
{
    assert(bell_storage_init() == ESP_OK && bell_profiles_load() == ESP_OK);
    assert(bell_schedule_load() == ESP_OK && bell_holidays_load() == ESP_OK);
    const exchange_t create_and_edit[] = {
        {"{\"cmd\":\"ADD_PROFILE\",\"id\":2,\"name\":\"Bench\",\"description\":\"परीक्षा\"}",
         REPLY_WITH_ID("success", "ADD_PROFILE", "Profile created and saved to flash", "2")},
        {"{\"cmd\":\"UPDATE_PROFILE\",\"id\":2,\"description\":\"Revised\"}",
         REPLY_WITH_ID("success", "UPDATE_PROFILE", "Profile updated and saved to flash", "2")},
        {"{\"cmd\":\"ADD_SCHEDULE\",\"id\":10,\"profile_id\":2,\"type\":\"WEEKLY\",\"days\":[0,1,6],\"time\":\"07:00\",\"duration\":1000}",
         REPLY_WITH_ID("success", "ADD_SCHEDULE", "Schedule 10 added and saved to flash", "10")},
        {"{\"cmd\":\"UPDATE_SCHEDULE\",\"id\":10,\"enabled\":false}",
         REPLY_WITH_ID("success", "UPDATE_SCHEDULE", "Schedule 10 updated and saved to flash", "10")},
        {"{\"cmd\":\"ADD_HOLIDAY\",\"id\":9,\"name\":\"Bench\",\"type\":\"VACATION\",\"start_date\":\"2028-02-29\",\"end_date\":\"2028-03-02\"}",
         REPLY_WITH_ID("success", "ADD_HOLIDAY", "Holiday/vacation added and saved to flash", "9")},
        {"{\"cmd\":\"UPDATE_HOLIDAY\",\"id\":9,\"enabled\":false}",
         REPLY_WITH_ID("success", "UPDATE_HOLIDAY", "Holiday/vacation updated and saved to flash", "9")},
    };
    unsigned profiles_before = mock_nvs_profile_commits;
    for (unsigned i = 0; i < 1000; ++i) {
        for (size_t j = 0; j < sizeof(create_and_edit) / sizeof(create_and_edit[0]); ++j) {
            expect_uart(create_and_edit[j].request, create_and_edit[j].reply);
        }
        if (i % 100 == 0) {
            assert(bell_profiles_load() == ESP_OK && bell_schedule_load() == ESP_OK && bell_holidays_load() == ESP_OK);
            bell_schedule_t schedule;
            bell_holiday_t holiday;
            bell_profile_t profile;
            assert(bell_schedule_get(10, &schedule) == ESP_OK && schedule.profile_id == 2 && !schedule.enabled);
            assert(bell_holidays_get(9, &holiday) == ESP_OK && !holiday.enabled && holiday.start_date == 20280229);
            assert(bell_profiles_get(2, &profile) == ESP_OK && strcmp(profile.description, "Revised") == 0);
        }
        expect_uart("{\"cmd\":\"DELETE_SCHEDULE\",\"id\":10}",
                    REPLY_WITH_ID("success", "DELETE_SCHEDULE", "Schedule 10 deleted from flash", "10"));
        expect_uart("{\"cmd\":\"DELETE_HOLIDAY\",\"id\":9}",
                    REPLY_WITH_ID("success", "DELETE_HOLIDAY", "Holiday/vacation deleted from flash", "9"));
        expect_uart("{\"cmd\":\"DELETE_PROFILE\",\"id\":2}",
                    REPLY_WITH_ID("success", "DELETE_PROFILE", "Profile deleted from flash", "2"));
    }
    assert(mock_nvs_commits == 3000 && mock_nvs_holiday_commits == 3000 &&
           mock_nvs_profile_commits == profiles_before + 3000 && mock_nvs_security_commits == 0);
    assert(!start_calls && !set_calls && live_allocations == 0);
    printf("METRIC {\"schedule_mutations\":3000,\"holiday_mutations\":3000,\"profile_mutations\":3000,"
           "\"stored_plan_reloads\":10,\"cjson_total_allocations\":%zu,\"cjson_peak_live_blocks\":%zu,"
           "\"cjson_final_live_blocks\":%zu}\n", total_allocations, peak_allocations, live_allocations);
}

static void test_profile_key_disappears_during_read(void)
{
    assert(bell_storage_init() == ESP_OK);
    mock_nvs_profiles = profiles_2;
    bool indexed;
    assert(bell_storage_key_exists("smartbell", "profiles", &indexed) == ESP_OK && indexed);
    // The SDK may drop a variable-length entry after its payload CRC check.
    mock_nvs_profile_read_error = ESP_ERR_NVS_NOT_FOUND;
    esp_err_t result = bell_profiles_load();
    if (result == ESP_OK) {
        bell_profile_t active;
        assert(bell_profiles_get_active(&active) == ESP_OK);
        fprintf(stderr, "Indexed profiles became unreadable, but active profile %d was published and %u profile write committed.\n",
                (int)active.id, mock_nvs_profile_commits);
    }
    assert(result == ESP_ERR_INVALID_RESPONSE && mock_nvs_profile_commits == 0 && mock_nvs_profiles == profiles_2);
    mock_nvs_profiles = NULL;
    mock_nvs_profile_read_error = ESP_OK;
    assert(bell_profiles_load() == ESP_ERR_INVALID_STATE && mock_nvs_profile_commits == 0);
}

static void test_schedule_key_disappears_during_read(void)
{
    mock_nvs_profiles = profiles_2;
    assert(bell_storage_init() == ESP_OK && bell_profiles_load() == ESP_OK);
    strcpy(mock_nvs_list, legacy_list);
    mock_nvs_list_exists = true;
    bool indexed;
    assert(bell_storage_key_exists("smartbell", "list", &indexed) == ESP_OK && indexed);
    mock_nvs_read_error = ESP_ERR_NVS_NOT_FOUND;
    esp_err_t result = bell_schedule_load();
    if (result == ESP_OK) {
        size_t count;
        assert(bell_schedule_count(&count) == ESP_OK);
        fprintf(stderr, "Indexed schedule list became unreadable, but %zu schedules were reported as valid.\n", count);
    }
    assert(result == ESP_ERR_INVALID_RESPONSE && mock_nvs_writes == 0 && strcmp(mock_nvs_list, legacy_list) == 0);
    mock_nvs_list_exists = false;
    mock_nvs_read_error = ESP_OK;
    assert(bell_schedule_load() == ESP_ERR_INVALID_STATE && mock_nvs_writes == 0);
}

int main(int argc, char **argv)
{
    cJSON_Hooks hooks = {.malloc_fn = counted_alloc, .free_fn = counted_free};
    cJSON_InitHooks(&hooks);
    if (argc == 2 && strcmp(argv[1], "stress") == 0) {
        RUN_CASE(test_json_parse_stress);
        RUN_CASE(test_storage_mutation_stress);
        return 0;
    }
    if (argc == 2 && strcmp(argv[1], "profile-read-fault") == 0) {
        RUN_CASE(test_profile_key_disappears_during_read);
        return 0;
    }
    if (argc == 2 && strcmp(argv[1], "schedule-read-fault") == 0) {
        RUN_CASE(test_schedule_key_disappears_during_read);
        return 0;
    }
    assert(argc == 1);
    RUN_CASE(test_malformed_requests);
    RUN_CASE(test_bell_commands);
    RUN_CASE(test_rtc_commands);
    RUN_CASE(test_limits_and_access);
    allocation_budget = SIZE_MAX;
    RUN_CASE(test_ble_security_dispatch);
    RUN_CASE(test_schedule_crud);
    RUN_CASE(test_ble_multipart_commands);
    RUN_CASE(test_schedule_profiles);
    RUN_CASE(test_profile_commands);
    RUN_CASE(test_profile_capacity_and_association_race);
    RUN_CASE(test_corrupt_profile_storage);
    RUN_CASE(test_holiday_commands);
    RUN_CASE(test_holiday_validation_and_storage);
    RUN_CASE(test_schedule_validation_and_capacity);
    RUN_CASE(test_schedule_protection);
    RUN_CASE(test_pin_change_command);
    puts("SmartBell command and schedule storage tests passed.");
    return 0;
}
