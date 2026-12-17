#include "bell_commands.h"

#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bell_holidays.h"
#include "bell_json.h"
#include "bell_output.h"
#include "bell_profiles.h"
#include "bell_schedule.h"
#include "bell_security.h"
#include "rtc_driver.h"
#include "sdkconfig.h"

#ifdef CONFIG_SMARTBELL_PROFILE_SCHEDULING
#include "profile_scheduler_commands.h"
#endif

#ifdef CONFIG_SMARTBELL_SCHEDULER_ENABLED
#include "bell_scheduler.h"
#endif

typedef struct {
    const char *cmd;
    const char *message;
    bool success;
    char datetime[sizeof("0000-00-00T00:00:00")];
    char detail[160];
    int32_t id;
    int32_t active_profile_id;
    int32_t profile_id;
    size_t count;
    cJSON *records;
#ifdef CONFIG_SMARTBELL_PROFILE_SCHEDULING
    cJSON *fields;
#endif
    const char *record_key;
    bool security_status;
    bool pin_change_required;
} command_reply_t;

static esp_err_t print_reply(const command_reply_t *reply, char *response, size_t capacity, size_t *length, bool ble)
{
    // These short-lived nodes borrow string storage. Printing does not allocate or mutate the strings.
    cJSON status = {.type = cJSON_String, .string = "status", .valuestring = reply->success ? "success" : "error"};
    cJSON cmd = {.type = cJSON_String, .string = "cmd", .valuestring = (char *)reply->cmd};
    cJSON message = {.type = cJSON_String, .string = "message", .valuestring = (char *)reply->message};
    cJSON rtc_ready = {.type = reply->success ? cJSON_True : cJSON_False, .string = "rtc_ready"};
    cJSON datetime = {.type = reply->success ? cJSON_String : cJSON_NULL, .string = "datetime",
                      .valuestring = (char *)reply->datetime};
    cJSON id = {.type = cJSON_Number, .string = "id", .valuedouble = reply->id};
    cJSON active_profile = {.type = cJSON_Number, .string = "active_profile_id", .valuedouble = reply->active_profile_id};
    cJSON profile = {.type = cJSON_Number, .string = "profile_id", .valuedouble = reply->profile_id};
    cJSON count = {.type = cJSON_Number, .string = "count", .valuedouble = reply->count};
    cJSON array = {.type = cJSON_Array, .string = (char *)reply->record_key};
    cJSON pin_required = {.type = reply->pin_change_required ? cJSON_True : cJSON_False,
                          .string = "pin_change_required"};
    cJSON reset_gpio = {.type = cJSON_Number, .string = "reset_gpio", .valuedouble = BELL_SECURITY_RESET_GPIO};
    cJSON object = {.type = cJSON_Object, .child = &status};
    status.next = &cmd;
    cmd.next = reply->message != NULL ? &message : &rtc_ready;
    rtc_ready.next = &datetime;
    if (reply->records != NULL) {
        cJSON *head = reply->active_profile_id > 0 ? &active_profile : &count;
        if (reply->message == NULL) {
            cmd.next = head;
        } else {
            message.next = head;
        }
        active_profile.next = reply->profile_id > 0 ? &profile : &count;
        profile.next = &count;
        count.next = &array;
        array.child = reply->records->child;
    } else if (reply->security_status) {
        cmd.next = &pin_required;
        pin_required.next = &reset_gpio;
    } else if (reply->id > 0) {
        message.next = &id;
    }
#ifdef CONFIG_SMARTBELL_PROFILE_SCHEDULING
    if (reply->fields != NULL) {
        cmd.next = reply->fields->child;
    }
#endif

    if (!cJSON_PrintPreallocated(&object, response, (int)capacity, false)) {
        if (ble) {
            response[0] = '\0';
            return ESP_ERR_INVALID_SIZE;
        }
        static const char fallback[] = "{\"status\":\"error\",\"cmd\":\"UNKNOWN\",\"message\":\"Response too long\"}";
        memcpy(response, fallback, sizeof(fallback));
    }
    size_t bytes = strlen(response);
    if (ble && bytes > BELL_BLE_MAX_RESPONSE_BYTES) {
        response[0] = '\0';
        return ESP_ERR_INVALID_SIZE;
    }
    *length = bytes;
    return ESP_OK;
}

static unsigned read_digits(const char *text, size_t length)
{
    unsigned number = 0;
    for (size_t i = 0; i < length; ++i) {
        number = number * 10U + (unsigned)(text[i] - '0');
    }
    return number;
}

static bool parse_datetime(const char *text, rtc_datetime_t *datetime)
{
    static const char pattern[] = "0000-00-00T00:00:00";
    if (strlen(text) != sizeof(pattern) - 1) {
        return false;
    }
    for (size_t i = 0; i < sizeof(pattern) - 1; ++i) {
        if (pattern[i] == '0' ? (text[i] < '0' || text[i] > '9') : (text[i] != pattern[i])) {
            return false;
        }
    }
    *datetime = (rtc_datetime_t){
        .year = read_digits(text, 4),
        .month = read_digits(text + 5, 2),
        .day = read_digits(text + 8, 2),
        .hour = read_digits(text + 11, 2),
        .minute = read_digits(text + 14, 2),
        .second = read_digits(text + 17, 2),
    };
    return true;
}

static void get_time(command_reply_t *reply)
{
    rtc_datetime_t datetime;
    reply->message = NULL;
    if (rtc_driver_get_time(&datetime) == ESP_OK) {
        int length = snprintf(reply->datetime, sizeof(reply->datetime), "%04u-%02u-%02uT%02u:%02u:%02u",
                              datetime.year, datetime.month, datetime.day,
                              datetime.hour, datetime.minute, datetime.second);
        reply->success = length == (int)sizeof(reply->datetime) - 1;
    }
}

static void sync_rtc(const cJSON *request, command_reply_t *reply)
{
    const cJSON *field;
    if (!bell_json_find_field(request, "datetime", &field)) {
        reply->message = "Invalid JSON command";
    } else if (!cJSON_IsString(field)) {
        reply->message = "datetime is required: YYYY-MM-DDTHH:MM:SS";
    } else {
        rtc_datetime_t datetime;
        esp_err_t error = ESP_ERR_INVALID_ARG;
        if (parse_datetime(field->valuestring, &datetime)) {
#ifdef CONFIG_SMARTBELL_SCHEDULER_ENABLED
            error = bell_scheduler_set_time(&datetime);
#else
            error = rtc_driver_set_time(&datetime);
#endif
        }
        if (error == ESP_OK) {
            reply->success = true;
            reply->message = "DS3231 RTC synchronized to supplied local date/time";
        } else if (error == ESP_ERR_INVALID_ARG) {
            reply->message = "Invalid local datetime; use YYYY-MM-DDTHH:MM:SS";
        } else {
            reply->message = "Unable to synchronize DS3231 RTC";
        }
    }
}

static void test_bell(const cJSON *request, command_reply_t *reply)
{
    const cJSON *field;
    if (!bell_json_find_field(request, "duration", &field)) {
        reply->message = "Invalid JSON command";
        return;
    }
    if (!bell_json_is_int(field) || field->valueint < BELL_MIN_DURATION_MS || field->valueint > BELL_MAX_DURATION_MS) {
        reply->message = "duration must be 1000..60000 milliseconds";
        return;
    }

    if (bell_output_is_ringing()) {
        reply->message = "Bell is already ringing";
        return;
    }
#ifdef CONFIG_SMARTBELL_SCHEDULER_ENABLED
    esp_err_t error = bell_scheduler_start_manual((uint32_t)field->valueint);
#else
    esp_err_t error = bell_output_start((uint32_t)field->valueint);
#endif
    reply->success = error == ESP_OK;
    if (reply->success) {
        reply->message = "Manual LED test started";
    } else if (error == ESP_ERR_INVALID_STATE && bell_output_is_ringing()) {
        reply->message = "Bell is already ringing";
    } else {
        reply->message = "Unable to start bell";
    }
}

static void report_schedule_result(bell_schedule_result_t result, int32_t id, command_reply_t *reply)
{
    reply->success = result.error == NULL;
    reply->id = result.include_id ? id : 0;
    if (result.save_failed) {
        snprintf(reply->detail, sizeof(reply->detail), "Unable to save changes to flash: %s", result.error);
        reply->message = reply->detail;
    } else if (result.error != NULL) {
        reply->message = result.error;
    }
}

static void list_schedules(const cJSON *request, command_reply_t *reply)
{
    const cJSON *all_field, *profile_field;
    if (!bell_json_find_field(request, "all", &all_field) ||
        !bell_json_find_field(request, "profile_id", &profile_field)) {
        return;
    }
    if (all_field != NULL && !cJSON_IsNull(all_field) && !cJSON_IsBool(all_field)) {
        reply->message = "all must be boolean";
        return;
    }
    bool filtered = profile_field != NULL && !cJSON_IsNull(profile_field);
    if (filtered && !bell_json_is_int(profile_field)) {
        reply->message = "profile_id must be integer";
        return;
    }
    int32_t profile_id = filtered ? profile_field->valueint : 0;
    bell_schedule_snapshot_t *snapshot = malloc(sizeof(*snapshot));
    if (snapshot == NULL) {
        reply->message = "Unable to list schedules: not enough RAM";
        return;
    }
    bell_schedule_result_t result = bell_schedule_get_all(cJSON_IsTrue(all_field), filtered ? &profile_id : NULL,
                                                          snapshot);
    report_schedule_result(result, profile_id, reply);
    if (reply->success) {
        reply->records = bell_schedule_list_to_json(snapshot->items, snapshot->count);
        reply->record_key = "schedules";
        reply->success = reply->records != NULL;
        reply->message = reply->success ? "Schedules loaded from ESP32 memory" : "Unable to list schedules: not enough RAM";
        reply->active_profile_id = snapshot->active_profile_id;
        reply->profile_id = snapshot->profile_id;
        reply->count = snapshot->count;
    }
    free(snapshot);
}

static void clear_schedules(const cJSON *request, command_reply_t *reply)
{
    const cJSON *confirm;
    if (!bell_json_find_field(request, "confirm", &confirm)) {
        return;
    }
    if (!cJSON_IsTrue(confirm)) {
        reply->message = "Use confirm:true to erase all schedules";
        return;
    }
#ifdef CONFIG_SMARTBELL_SCHEDULER_ENABLED
    if (bell_scheduler_begin_edit() != ESP_OK) {
        reply->message = "Unable to save changes to flash: scheduler unavailable";
        return;
    }
#endif
    bell_schedule_result_t result = bell_schedule_clear();
#ifdef CONFIG_SMARTBELL_SCHEDULER_ENABLED
    bell_scheduler_end_edit(result.error == NULL ? BELL_SCHEDULE_EDIT_CLEARED : BELL_SCHEDULE_EDIT_FAILED, 0);
#endif
    report_schedule_result(result, 0, reply);
    if (reply->success) {
        reply->message = "All schedules deleted from flash";
    }
}

static void modify_schedule(const cJSON *request, command_reply_t *reply)
{
    const cJSON *field;
    if (!bell_json_find_field(request, "id", &field)) {
        return;
    }
    if (!bell_json_is_int(field) || field->valueint <= 0) {
        reply->message = "A positive id is required";
        return;
    }
    int32_t id = field->valueint;
    bell_schedule_result_t result;
    const char *action;
#ifdef CONFIG_SMARTBELL_SCHEDULER_ENABLED
    if (bell_scheduler_begin_edit() != ESP_OK) {
        reply->message = "Unable to save changes to flash: scheduler unavailable";
        reply->id = id;
        return;
    }
    bell_scheduler_edit_t edit = BELL_SCHEDULE_EDIT_SAVED;
#endif
    if (strcmp(reply->cmd, "ADD_SCHEDULE") == 0) {
        result = bell_schedule_add(id, request);
        action = "added and saved to flash";
    } else if (strcmp(reply->cmd, "UPDATE_SCHEDULE") == 0) {
        result = bell_schedule_update(id, request);
        action = "updated and saved to flash";
    } else {
        result = bell_schedule_delete(id);
        action = "deleted from flash";
#ifdef CONFIG_SMARTBELL_SCHEDULER_ENABLED
        edit = BELL_SCHEDULE_EDIT_DELETED;
#endif
    }
#ifdef CONFIG_SMARTBELL_SCHEDULER_ENABLED
    bell_scheduler_end_edit(result.error == NULL ? edit : BELL_SCHEDULE_EDIT_FAILED, id);
#endif
    report_schedule_result(result, id, reply);
    if (reply->success) {
        snprintf(reply->detail, sizeof(reply->detail), "Schedule %" PRId32 " %s", id, action);
        reply->message = reply->detail;
        reply->id = id;
    }
}

static void list_profiles(command_reply_t *reply)
{
    bell_profiles_snapshot_t *snapshot = malloc(sizeof(*snapshot));
    if (snapshot == NULL) {
        reply->message = "Unable to list profiles: not enough RAM";
        return;
    }
    esp_err_t error = bell_profiles_get_all(snapshot);
    if (error == ESP_OK) {
        reply->records = bell_profiles_list_to_json(snapshot);
        reply->success = reply->records != NULL;
        reply->record_key = "profiles";
        reply->active_profile_id = snapshot->active_id;
        reply->count = snapshot->count;
        reply->message = reply->success ? NULL : "Unable to list profiles: not enough RAM";
    } else {
        reply->message = error == ESP_ERR_NOT_FOUND ? "Unable to load profiles from flash" :
                         "Unable to verify profile schedules";
    }
    free(snapshot);
}

static bool handle_profile_command(const cJSON *request, command_reply_t *reply)
{
    if (strcmp(reply->cmd, "GET_PROFILES") == 0) {
        list_profiles(reply);
        return true;
    }
    enum { ADD, UPDATE, DELETE, ACTIVATE };
    static const char *const names[] = {"ADD_PROFILE", "UPDATE_PROFILE", "DELETE_PROFILE", "SET_ACTIVE_PROFILE"};
    static const char *const success[] = {"Profile created and saved to flash", "Profile updated and saved to flash",
                                          "Profile deleted from flash", "Active profile changed and saved to flash"};
    size_t operation = 0;
    while (operation < sizeof(names) / sizeof(names[0]) && strcmp(reply->cmd, names[operation]) != 0) {
        ++operation;
    }
    if (operation == sizeof(names) / sizeof(names[0])) {
        return false;
    }
    const cJSON *field;
    if (!bell_json_find_field(request, "id", &field)) {
        return true;
    }
    if (!bell_json_is_int(field) || field->valueint <= 0) {
        reply->message = "A positive profile id is required";
        return true;
    }

    int32_t id = field->valueint;
    bell_profiles_result_t result;
    switch (operation) {
    case ADD:
        result = bell_profiles_add(id, request);
        break;
    case UPDATE:
        result = bell_profiles_update(id, request);
        break;
    case DELETE:
        result = bell_profiles_delete(id);
        break;
    default:
#ifdef CONFIG_SMARTBELL_PROFILE_SCHEDULING
        if (bell_scheduler_refresh_profile() != ESP_OK) {
            reply->id = id;
            reply->message = "Scheduler unavailable";
            return true;
        }
#endif
        result = bell_profiles_set_active(id);
        break;
    }
    reply->success = result.error == NULL;
    reply->id = reply->success || result.include_id ? id : 0;
    reply->message = reply->success ? success[operation] : result.error;
    if (result.save_failed) {
        snprintf(reply->detail, sizeof(reply->detail), "Flash save failed: %s", result.error);
        reply->message = reply->detail;
    }
    return true;
}

static void list_holidays(command_reply_t *reply)
{
    bell_holidays_snapshot_t *snapshot = malloc(sizeof(*snapshot));
    if (snapshot == NULL) {
        reply->message = "Unable to list holidays: not enough RAM";
        return;
    }
    if (bell_holidays_get_all(snapshot) == ESP_OK) {
        reply->records = bell_holidays_list_to_json(snapshot);
        reply->success = reply->records != NULL;
        reply->record_key = "holidays";
        reply->count = snapshot->count;
        reply->message = reply->success ? NULL : "Unable to list holidays: not enough RAM";
    } else {
        reply->message = "Unable to load holidays from flash";
    }
    free(snapshot);
}

static bool handle_holiday_command(const cJSON *request, command_reply_t *reply)
{
    if (strcmp(reply->cmd, "GET_HOLIDAYS") == 0) {
        list_holidays(reply);
        return true;
    }
    enum { ADD, UPDATE, DELETE, CLEAR };
    static const char *const names[] = {"ADD_HOLIDAY", "UPDATE_HOLIDAY", "DELETE_HOLIDAY", "CLEAR_HOLIDAYS"};
    static const char *const success[] = {"Holiday/vacation added and saved to flash",
                                          "Holiday/vacation updated and saved to flash",
                                          "Holiday/vacation deleted from flash", "All holidays deleted from flash"};
    size_t operation = 0;
    while (operation < sizeof(names) / sizeof(names[0]) && strcmp(reply->cmd, names[operation]) != 0) {
        ++operation;
    }
    if (operation == sizeof(names) / sizeof(names[0])) {
        return false;
    }

    const cJSON *field;
    int32_t id = 0;
    if (operation == CLEAR) {
        if (!bell_json_find_field(request, "confirm", &field)) {
            return true;
        }
        if (!cJSON_IsTrue(field)) {
            reply->message = "Use confirm:true to clear all holidays";
            return true;
        }
    } else {
        if (!bell_json_find_field(request, "id", &field)) {
            return true;
        }
        if (!bell_json_is_int(field) || field->valueint <= 0) {
            reply->message = "A positive holiday id is required";
            return true;
        }
        id = field->valueint;
    }

    bell_holidays_result_t result;
    switch (operation) {
    case ADD:
        result = bell_holidays_add(id, request);
        break;
    case UPDATE:
        result = bell_holidays_update(id, request);
        break;
    case DELETE:
        result = bell_holidays_delete(id);
        break;
    default:
        result = bell_holidays_clear();
        break;
    }
    reply->success = result.error == NULL;
    reply->id = reply->success || result.include_id ? id : 0;
    reply->message = reply->success ? success[operation] : result.error;
    if (result.save_failed) {
        snprintf(reply->detail, sizeof(reply->detail), "Flash save failed: %s", result.error);
        reply->message = reply->detail;
    }
    return true;
}

static bool dispatch(const cJSON *request, command_reply_t *reply)
{
    const cJSON *cmd;
    if (!bell_json_find_field(request, "cmd", &cmd)) {
        return false;
    }
    if (!cJSON_IsString(cmd)) {
        reply->message = "cmd must be a string";
        return false;
    }
    reply->cmd = cmd->valuestring;

    if (strcmp(reply->cmd, "GET_TIME") == 0) {
        get_time(reply);
    } else if (strcmp(reply->cmd, "SYNC_RTC") == 0) {
        sync_rtc(request, reply);
    } else if (strcmp(reply->cmd, "TEST_BELL") == 0) {
        test_bell(request, reply);
    } else if (strcmp(reply->cmd, "STOP_BELL") == 0) {
#ifdef CONFIG_SMARTBELL_SCHEDULER_ENABLED
        reply->success = bell_scheduler_stop_all() == ESP_OK;
#else
        reply->success = bell_output_stop() == ESP_OK;
#endif
        reply->message = reply->success ? "Bell stopped and pending rings cleared" : "Unable to stop bell";
    } else if (strcmp(reply->cmd, "GET_SCHEDULES") == 0) {
        list_schedules(request, reply);
    } else if (strcmp(reply->cmd, "CLEAR_SCHEDULES") == 0) {
        clear_schedules(request, reply);
    } else if (strcmp(reply->cmd, "ADD_SCHEDULE") == 0 || strcmp(reply->cmd, "UPDATE_SCHEDULE") == 0 ||
               strcmp(reply->cmd, "DELETE_SCHEDULE") == 0) {
        modify_schedule(request, reply);
    } else if (!handle_profile_command(request, reply) && !handle_holiday_command(request, reply)) {
#ifdef CONFIG_SMARTBELL_PROFILE_SCHEDULING
        profile_scheduler_reply_t profile = {0};
        if (handle_profile_scheduler_command(reply->cmd, request, &profile)) {
            reply->message = profile.message;
            reply->success = profile.success;
            reply->id = profile.id;
            reply->fields = profile.fields;
            return true;
        }
#endif
        reply->message = "Unknown command";
        return false;
    }
    return true;
}

static void trace_app_command(const char *name)
{
#ifdef CONFIG_SMARTBELL_SERIAL_APP_COMMANDS
    puts(name);
    fflush(stdout);
#else
    (void)name;
#endif
}

static bool handle_ble_security(const cJSON *request, const bell_command_context_t *context, command_reply_t *reply)
{
    const cJSON *field;
    const char *cmd = cJSON_IsObject(request) && bell_json_find_field(request, "cmd", &field) &&
                      cJSON_IsString(field) ? field->valuestring : NULL;
    if (cmd != NULL && strcmp(cmd, "GET_SECURITY_STATUS") == 0) {
        trace_app_command(cmd);
        reply->cmd = cmd;
        reply->success = true;
        reply->security_status = true;
        reply->pin_change_required = context->pin_change_required;
        return true;
    }
    if (cmd != NULL && strcmp(cmd, "CHANGE_PIN") == 0) {
        trace_app_command(cmd);
        const cJSON *current, *requested;
        bool valid_fields = bell_json_find_field(request, "current_pin", &current) &&
                            bell_json_find_field(request, "new_pin", &requested) &&
                            cJSON_IsString(current) && cJSON_IsString(requested);
        const char *error = bell_security_stage_pin_change(valid_fields ? current->valuestring : NULL,
                                                          valid_fields ? requested->valuestring : NULL);
        reply->cmd = cmd;
        reply->success = error == NULL;
        reply->message = reply->success ? "PIN staged; rebooting" : error;
        return true;
    }
    if (context->pin_change_required && (cmd == NULL || strcmp(cmd, "GET_TIME") != 0)) {
        reply->cmd = "SECURITY";
        reply->message = "Change default pairing PIN first";
        return true;
    }

    return false;
}

esp_err_t bell_commands_process(const char *request, size_t request_length,
                                const bell_command_context_t *context,
                                char *response, size_t response_capacity, size_t *response_length)
{
    if (response_length != NULL) {
        *response_length = 0;
    }
    if (request == NULL || context == NULL || response == NULL || response_length == NULL ||
        (context->transport != BELL_TRANSPORT_UART && context->transport != BELL_TRANSPORT_BLE)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (response_capacity < BELL_COMMAND_MIN_RESPONSE_CAPACITY || response_capacity > INT_MAX) {
        return ESP_ERR_INVALID_SIZE;
    }
    response[0] = '\0';
    bool ble = context->transport == BELL_TRANSPORT_BLE;
    if (ble && !context->authenticated) {
        return ESP_ERR_INVALID_STATE;
    }
    size_t max_capacity = ble ? BELL_BLE_RESPONSE_BUFFER_BYTES : BELL_UART_MAX_RESPONSE_BYTES + 1;
    if (response_capacity > max_capacity) {
        response_capacity = max_capacity;
    }

    command_reply_t reply = {.cmd = "UNKNOWN", .message = "Invalid JSON command"};
    unsigned max_request = ble ? BELL_BLE_MAX_JSON_BYTES : BELL_UART_MAX_JSON_BYTES;
    if (request_length > max_request) {
        char message[sizeof("Command too long (max 65535 chars)")];
        snprintf(message, sizeof(message), "Command too long (max %u chars)", max_request);
        reply.message = message;
        return print_reply(&reply, response, response_capacity, response_length, ble);
    }

    cJSON *root = bell_json_parse(request, request_length);
    bool security_handled = ble && handle_ble_security(root, context, &reply);
    if (!security_handled && cJSON_IsObject(root)) {
        if (dispatch(root, &reply) && ble) {
            trace_app_command(reply.cmd);
        }
    }
    esp_err_t result = print_reply(&reply, response, response_capacity, response_length, ble);
    cJSON_Delete(reply.records);
#ifdef CONFIG_SMARTBELL_PROFILE_SCHEDULING
    cJSON_Delete(reply.fields);
#endif
    cJSON_Delete(root);
    return result;
}
