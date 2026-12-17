#include "sdkconfig.h"

#ifdef CONFIG_SMARTBELL_PROFILE_SCHEDULING

#include "profile_scheduler_commands.h"

#include <stdio.h>
#include <string.h>

#include "bell_date.h"
#include "bell_json.h"
#include "bell_profile_scheduler.h"
#include "bell_scheduler.h"

static const char storage_unavailable[] = "Profile activation storage unavailable";
static const char memory_error[] = "Unable to build profile scheduler response: not enough RAM";

static bool parse_clock(const char *text, uint32_t *seconds)
{
    if (strlen(text) != BELL_PROFILE_SCHEDULE_TIME_CAPACITY - 1 || text[2] != ':' || text[5] != ':') {
        return false;
    }
    unsigned parts[3];
    for (size_t i = 0; i < 3; ++i) {
        char tens = text[i * 3], ones = text[i * 3 + 1];
        if (tens < '0' || tens > '9' || ones < '0' || ones > '9') {
            return false;
        }
        parts[i] = (unsigned)(tens - '0') * 10 + (unsigned)(ones - '0');
    }
    if (parts[0] >= 24 || parts[1] >= 60 || parts[2] >= 60) {
        return false;
    }
    *seconds = parts[0] * 3600 + parts[1] * 60 + parts[2];
    return true;
}

static void format_clock(uint32_t seconds, char time[BELL_PROFILE_SCHEDULE_TIME_CAPACITY])
{
    snprintf(time, BELL_PROFILE_SCHEDULE_TIME_CAPACITY, "%02u:%02u:%02u",
             (unsigned)(seconds / 3600 % 24), (unsigned)(seconds / 60 % 60), (unsigned)(seconds % 60));
}

static const char *parse_patch(const cJSON *request, bell_profile_schedule_patch_t *patch, bool enable_only)
{
    enum { PROFILE, START_DATE, START_TIME, END_DATE, END_TIME, ENABLED, FIELD_COUNT };
    static const char *const names[] = {"profile_id", "start_date", "start_time", "end_date", "end_time", "enabled"};
    static const unsigned masks[] = {BELL_PROFILE_SCHEDULE_PROFILE, BELL_PROFILE_SCHEDULE_START_DATE,
        BELL_PROFILE_SCHEDULE_START_TIME, BELL_PROFILE_SCHEDULE_END_DATE, BELL_PROFILE_SCHEDULE_END_TIME,
        BELL_PROFILE_SCHEDULE_ENABLED};
    for (size_t i = enable_only ? ENABLED : PROFILE; i < FIELD_COUNT; ++i) {
        const cJSON *field;
        if (!bell_json_find_field(request, names[i], &field)) {
            return "Invalid JSON command";
        }
        if (field == NULL) {
            continue;
        }
        patch->fields |= masks[i];
        if (i == PROFILE) {
            if (!bell_json_is_int(field) || field->valueint <= 0) {
                return "profile_id must be a positive integer";
            }
            patch->period.profile_id = field->valueint;
        } else if (i == ENABLED) {
            if (!cJSON_IsBool(field)) {
                return "enabled must be true or false";
            }
            patch->period.enabled = cJSON_IsTrue(field);
        } else {
            bool date = i == START_DATE || i == END_DATE;
            bell_profile_schedule_time_t *endpoint = i == START_DATE || i == START_TIME ?
                                                      &patch->period.start : &patch->period.end;
            if (!cJSON_IsString(field) || !(date ? bell_date_parse(field->valuestring, &endpoint->date) :
                                                  parse_clock(field->valuestring, &endpoint->second))) {
                return date ? "Use a valid local date YYYY-MM-DD in 2000..2099" : "Use a valid local time HH:MM:SS";
            }
        }
    }
    return enable_only && patch->fields == 0 ? "enabled must be true or false" : NULL;
}

static cJSON *period_json(const bell_profile_schedule_t *period)
{
    char start_date[BELL_DATE_TEXT_CAPACITY], end_date[BELL_DATE_TEXT_CAPACITY];
    char start_time[BELL_PROFILE_SCHEDULE_TIME_CAPACITY], end_time[BELL_PROFILE_SCHEDULE_TIME_CAPACITY];
    bell_date_format(period->start.date, start_date);
    bell_date_format(period->end.date, end_date);
    format_clock(period->start.second, start_time);
    format_clock(period->end.second, end_time);
    cJSON *item = cJSON_CreateObject();
    if (item == NULL || !cJSON_AddNumberToObject(item, "id", period->id) ||
        !cJSON_AddNumberToObject(item, "profile_id", period->profile_id) ||
        !cJSON_AddStringToObject(item, "start_date", start_date) ||
        !cJSON_AddStringToObject(item, "start_time", start_time) ||
        !cJSON_AddStringToObject(item, "end_date", end_date) ||
        !cJSON_AddStringToObject(item, "end_time", end_time) ||
        !cJSON_AddBoolToObject(item, "enabled", period->enabled)) {
        cJSON_Delete(item);
        return NULL;
    }
    return item;
}

static bool add_period(cJSON *object, const char *key, const bell_profile_schedule_t *period)
{
    cJSON *item = period->id > 0 ? period_json(period) : cJSON_CreateNull();
    if (item == NULL || !cJSON_AddItemToObject(object, key, item)) {
        cJSON_Delete(item);
        return false;
    }
    return true;
}

static void finish_fields(profile_scheduler_reply_t *reply, cJSON *fields, bool complete)
{
    if (complete) {
        reply->success = true;
        reply->message = NULL;
        reply->fields = fields;
    } else {
        cJSON_Delete(fields);
        reply->message = memory_error;
    }
}

static void get_default(profile_scheduler_reply_t *reply)
{
    bell_profile_t profile;
    if (bell_profile_scheduler_default(&profile) != ESP_OK) {
        reply->message = "Default profile unavailable";
        return;
    }
    cJSON *fields = cJSON_CreateObject();
    bool complete = fields != NULL && cJSON_AddNumberToObject(fields, "profile_id", profile.id) &&
                    cJSON_AddStringToObject(fields, "name", profile.name);
    finish_fields(reply, fields, complete);
}

static void get_status(profile_scheduler_reply_t *reply)
{
    // A stopped bell scheduler cannot maintain the cached RTC sample.
    if (!bell_scheduler_is_running() && bell_scheduler_refresh_profile() != ESP_OK) {
        reply->message = "Scheduler unavailable";
        return;
    }
    bell_profile_scheduler_status_t status;
    if (bell_profile_scheduler_status(&status) != ESP_OK) {
        reply->message = storage_unavailable;
        return;
    }
    char now[20], end[20], date[BELL_DATE_TEXT_CAPACITY], time[BELL_PROFILE_SCHEDULE_TIME_CAPACITY];
    bool active = status.current.id > 0;
    if (status.rtc_valid) {
        bell_date_format(status.now.year * 10000U + status.now.month * 100U + status.now.day, date);
        format_clock(status.now.hour * 3600U + status.now.minute * 60U + status.now.second, time);
        snprintf(now, sizeof(now), "%sT%s", date, time);
    }
    if (active) {
        bell_date_format(status.current.end.date, date);
        format_clock(status.current.end.second, time);
        snprintf(end, sizeof(end), "%sT%s", date, time);
    }
    cJSON *fields = cJSON_CreateObject();
    bool complete = fields != NULL &&
        cJSON_AddBoolToObject(fields, "rtc_valid", status.rtc_valid) &&
        (status.rtc_valid ? cJSON_AddStringToObject(fields, "datetime", now) : cJSON_AddNullToObject(fields, "datetime")) &&
        cJSON_AddNumberToObject(fields, "default_profile_id", status.default_id) &&
        cJSON_AddStringToObject(fields, "default_profile_name", status.default_name) &&
        cJSON_AddNumberToObject(fields, "active_profile_id", status.effective_id) &&
        cJSON_AddStringToObject(fields, "active_profile_name", status.effective_name) &&
        cJSON_AddStringToObject(fields, "source", active ? "SCHEDULED" : "DEFAULT") &&
        (active ? cJSON_AddNumberToObject(fields, "activation_id", status.current.id) :
                  cJSON_AddNullToObject(fields, "activation_id")) &&
        (active ? cJSON_AddStringToObject(fields, "activation_end", end) :
                  cJSON_AddNullToObject(fields, "activation_end")) &&
        add_period(fields, "next_activation", &status.next) &&
        cJSON_AddNumberToObject(fields, "count", status.total) &&
        cJSON_AddNumberToObject(fields, "enabled_count", status.enabled);
    finish_fields(reply, fields, complete);
}

static void list_periods(const cJSON *request, profile_scheduler_reply_t *reply)
{
    const cJSON *limit_field, *after_field;
    if (!bell_json_find_field(request, "limit", &limit_field) || !bell_json_find_field(request, "after_id", &after_field)) {
        return;
    }
    if (limit_field != NULL && (!bell_json_is_int(limit_field) || limit_field->valueint < 1 ||
                                limit_field->valueint > BELL_PROFILE_SCHEDULE_PAGE_SIZE)) {
        reply->message = "limit must be an integer from 1 to 16";
        return;
    }
    if (after_field != NULL && (!bell_json_is_int(after_field) || after_field->valueint < 0)) {
        reply->message = "after_id must be a nonnegative integer";
        return;
    }
    bell_profile_schedule_t items[BELL_PROFILE_SCHEDULE_PAGE_SIZE];
    size_t count, total;
    int32_t next;
    size_t limit = limit_field != NULL ? (size_t)limit_field->valueint : BELL_PROFILE_SCHEDULE_PAGE_SIZE;
    int32_t after = after_field == NULL ? 0 : after_field->valueint;
    if (bell_profile_scheduler_list(after, items, limit, &count, &total, &next) != ESP_OK) {
        reply->message = storage_unavailable;
        return;
    }
    cJSON *fields = cJSON_CreateObject();
    cJSON *array = NULL;
    if (fields != NULL && cJSON_AddNumberToObject(fields, "count", count) &&
        cJSON_AddNumberToObject(fields, "total", total) &&
        (next > 0 ? cJSON_AddNumberToObject(fields, "next_after_id", next) : cJSON_AddNullToObject(fields, "next_after_id"))) {
        array = cJSON_AddArrayToObject(fields, "schedules");
    }
    bool complete = array != NULL;
    for (size_t i = 0; complete && i < count; ++i) {
        cJSON *item = period_json(&items[i]);
        if (item == NULL || !cJSON_AddItemToArray(array, item)) {
            cJSON_Delete(item);
            complete = false;
        }
    }
    finish_fields(reply, fields, complete);
}

bool handle_profile_scheduler_command(const char *command, const cJSON *request, profile_scheduler_reply_t *reply)
{
    enum { ADD, UPDATE, ENABLE, DELETE, GET, LIST, SET_DEFAULT, GET_DEFAULT, STATUS, COMMAND_COUNT };
    static const char *const commands[] = {"ADD_PROFILE_SCHEDULE", "UPDATE_PROFILE_SCHEDULE", "ENABLE_PROFILE_SCHEDULE",
        "DELETE_PROFILE_SCHEDULE", "GET_PROFILE_SCHEDULE", "GET_PROFILE_SCHEDULES", "SET_DEFAULT_PROFILE",
        "GET_DEFAULT_PROFILE", "GET_PROFILE_SCHEDULER_STATUS"};
    size_t op = 0;
    while (op < COMMAND_COUNT && strcmp(command, commands[op]) != 0) {
        ++op;
    }
    if (op == COMMAND_COUNT) {
        return false;
    }
    reply->message = "Invalid JSON command";
    if (op == LIST) {
        list_periods(request, reply);
        return true;
    }
    if (op == GET_DEFAULT || op == STATUS) {
        if (op == GET_DEFAULT) {
            get_default(reply);
        } else {
            get_status(reply);
        }
        return true;
    }

    const cJSON *id_field;
    if (!bell_json_find_field(request, op == SET_DEFAULT ? "profile_id" : "id", &id_field)) {
        return true;
    }
    if (op == ADD && id_field != NULL) {
        reply->message = "Firmware assigns the profile activation ID";
        return true;
    }
    if (op != ADD && (!bell_json_is_int(id_field) || id_field->valueint <= 0)) {
        reply->message = op == SET_DEFAULT ? "profile_id must be a positive integer" : "A positive id is required";
        return true;
    }
    int32_t id = op == ADD ? 0 : id_field->valueint;
    reply->id = id;
    if (op == SET_DEFAULT) {
        bell_profiles_result_t result = bell_profiles_set_default(id);
        reply->success = result.error == NULL;
        reply->message = reply->success ? "Default profile saved to flash" : result.error;
        return true;
    }
    if (op == GET) {
        bell_profile_schedule_t period;
        esp_err_t error = bell_profile_scheduler_get(id, &period);
        if (error == ESP_OK) {
            cJSON *fields = cJSON_CreateObject();
            finish_fields(reply, fields, fields != NULL && add_period(fields, "schedule", &period));
        } else {
            reply->message = error == ESP_ERR_NOT_FOUND ? "Profile activation ID not found" : storage_unavailable;
        }
        return true;
    }

    bell_profile_schedule_patch_t patch = {0};
    if (op != DELETE) {
        const char *error = parse_patch(request, &patch, op == ENABLE);
        if (error != NULL) {
            reply->message = error;
            return true;
        }
    }
    if (bell_scheduler_begin_edit() != ESP_OK) {
        reply->message = "Scheduler unavailable";
        return true;
    }
    static const bell_profile_schedule_edit_t edits[] = {BELL_PROFILE_SCHEDULE_ADD, BELL_PROFILE_SCHEDULE_UPDATE,
                                                        BELL_PROFILE_SCHEDULE_ENABLE, BELL_PROFILE_SCHEDULE_DELETE};
    bell_profile_schedule_result_t result = bell_profile_scheduler_edit(edits[op], id, &patch);
    bell_scheduler_end_edit(result.reevaluate ? BELL_SCHEDULER_PROFILE_PERIOD_EDIT : BELL_SCHEDULE_EDIT_FAILED, 0);
    static const char *const saved[] = {"Profile activation period added", "Profile activation period updated",
                                        "Profile activation period enabled", "Profile activation period deleted"};
    reply->success = result.error == NULL;
    reply->id = result.id;
    reply->message = !reply->success ? result.error : op == ENABLE && !patch.period.enabled ?
                     "Profile activation period disabled" : saved[op];
    return true;
}

#endif
