#include "schedule_json.h"

#include <stdio.h>
#include <string.h>

#include "bell_date.h"
#include "bell_json.h"

typedef struct {
    const cJSON *id;
    const cJSON *profile;
    const cJSON *type;
    const cJSON *name;
    const cJSON *time;
    const cJSON *duration;
    const cJSON *enabled;
    const cJSON *days;
    const cJSON *dates;
} schedule_fields_t;

static bool read_fields(const cJSON *object, schedule_fields_t *fields)
{
    return cJSON_IsObject(object) &&
           bell_json_find_field(object, "id", &fields->id) &&
           bell_json_find_field(object, "profile_id", &fields->profile) &&
           bell_json_find_field(object, "type", &fields->type) &&
           bell_json_find_field(object, "name", &fields->name) &&
           bell_json_find_field(object, "time", &fields->time) &&
           bell_json_find_field(object, "duration", &fields->duration) &&
           bell_json_find_field(object, "enabled", &fields->enabled) &&
           bell_json_find_field(object, "days", &fields->days) &&
           bell_json_find_field(object, "dates", &fields->dates);
}

static bool present(const cJSON *value)
{
    return value != NULL && !cJSON_IsNull(value);
}

static bool matches_pattern(const char *text, const char *pattern)
{
    if (strlen(text) != strlen(pattern)) {
        return false;
    }
    for (size_t i = 0; pattern[i] != '\0'; ++i) {
        if (pattern[i] == '0' ? (text[i] < '0' || text[i] > '9') : (text[i] != pattern[i])) {
            return false;
        }
    }
    return true;
}

static unsigned digits(const char *text, size_t count)
{
    unsigned value = 0;
    for (size_t i = 0; i < count; ++i) {
        value = value * 10U + (unsigned)(text[i] - '0');
    }
    return value;
}

static bool parse_time(const char *text, bell_schedule_t *item)
{
    if (!matches_pattern(text, "00:00")) {
        return false;
    }
    unsigned hour = digits(text, 2);
    unsigned minute = digits(text + 3, 2);
    if (hour > 23 || minute > 59) {
        return false;
    }
    item->hour = hour;
    item->minute = minute;
    return true;
}

static const char *apply_weekly(const schedule_fields_t *fields, bell_schedule_t *item)
{
    if (present(fields->dates)) {
        return "WEEKLY schedules use days, not dates";
    }
    if (present(fields->days)) {
        if (!cJSON_IsArray(fields->days)) {
            return "days must be an array";
        }
        uint8_t mask = 0;
        const cJSON *day;
        cJSON_ArrayForEach(day, fields->days) {
            if (!bell_json_is_int(day) || day->valueint < 0 || day->valueint > 6) {
                return "days must contain numbers 0..6 (Sun..Sat)";
            }
            mask |= 1U << day->valueint;
        }
        item->days_mask = mask;
    }
    item->date_count = 0;
    return item->days_mask == 0 ? "WEEKLY needs at least one valid day" : NULL;
}

static const char *apply_dates(const schedule_fields_t *fields, bell_schedule_t *item)
{
    if (present(fields->days)) {
        return "DATES schedules use dates, not days";
    }
    if (present(fields->dates)) {
        if (!cJSON_IsArray(fields->dates)) {
            return "dates must be an array";
        }
        item->date_count = 0;
        const cJSON *date;
        cJSON_ArrayForEach(date, fields->dates) {
            uint32_t key;
            if (!cJSON_IsString(date) || !bell_date_parse(date->valuestring, &key)) {
                return "dates must be valid YYYY-MM-DD values (2000..2099)";
            }
            size_t index = 0;
            while (index < item->date_count && item->dates[index] != key) {
                ++index;
            }
            if (index < item->date_count) {
                continue;
            }
            if (item->date_count == BELL_MAX_SCHEDULE_DATES) {
                return "too many dates in one schedule (max 10)";
            }
            item->dates[item->date_count++] = key;
        }
    }
    item->days_mask = 0;
    return item->date_count == 0 ? "DATES needs at least one date" : NULL;
}

const char *schedule_apply_fields(const cJSON *object, bell_schedule_t *item, bool creating)
{
    schedule_fields_t fields;
    if (!read_fields(object, &fields)) {
        return "Invalid JSON command";
    }
    if (creating) {
        if (!bell_json_is_int(fields.id) || fields.id->valueint <= 0) {
            return "id must be a positive integer";
        }
        item->id = fields.id->valueint;
        if (!cJSON_IsString(fields.type) || !cJSON_IsString(fields.time) || !bell_json_is_int(fields.duration)) {
            return "new schedule needs type, time, duration, and id";
        }
    }

    if (present(fields.profile)) {
        if (!bell_json_is_int(fields.profile) || fields.profile->valueint <= 0) {
            return "profile_id must be a positive integer";
        }
        item->profile_id = fields.profile->valueint;
    }
    if (present(fields.type)) {
        if (!cJSON_IsString(fields.type)) {
            return "type must be a string";
        }
        bell_schedule_type_t type;
        if (strcmp(fields.type->valuestring, "WEEKLY") == 0) {
            type = BELL_SCHEDULE_WEEKLY;
        } else if (strcmp(fields.type->valuestring, "DATES") == 0) {
            type = BELL_SCHEDULE_DATES;
        } else {
            return "type must be WEEKLY or DATES";
        }
        if (item->type != type) {
            item->type = type;
            item->days_mask = 0;
            item->date_count = 0;
        }
    }
    if (present(fields.name)) {
        if (!cJSON_IsString(fields.name)) {
            return "name must be text";
        }
        size_t length = strlen(fields.name->valuestring);
        if (length == 0 || length >= sizeof(item->name)) {
            return "name must contain 1 to 24 characters";
        }
        memcpy(item->name, fields.name->valuestring, length + 1);
    }
    if (present(fields.time) && (!cJSON_IsString(fields.time) || !parse_time(fields.time->valuestring, item))) {
        return "time must be HH:MM (24-hour format)";
    }
    if (present(fields.duration)) {
        if (!bell_json_is_int(fields.duration) || fields.duration->valueint < BELL_MIN_DURATION_MS ||
            fields.duration->valueint > BELL_MAX_DURATION_MS) {
            return "duration must be 1000..60000 milliseconds";
        }
        item->duration_ms = fields.duration->valueint;
    }
    if (present(fields.enabled)) {
        if (!cJSON_IsBool(fields.enabled)) {
            return "enabled must be true or false";
        }
        item->enabled = cJSON_IsTrue(fields.enabled);
    }
    return item->type == BELL_SCHEDULE_WEEKLY ? apply_weekly(&fields, item) : apply_dates(&fields, item);
}

static bool append_item(cJSON *array, cJSON *value)
{
    if (value != NULL && cJSON_AddItemToArray(array, value)) {
        return true;
    }
    cJSON_Delete(value);
    return false;
}

static bool add_occurrences(cJSON *record, const bell_schedule_t *schedule)
{
    if (schedule->type == BELL_SCHEDULE_WEEKLY) {
        cJSON *days = cJSON_AddArrayToObject(record, "days");
        if (days == NULL) {
            return false;
        }
        for (unsigned day = 0; day < 7; ++day) {
            if ((schedule->days_mask & (1U << day)) && !append_item(days, cJSON_CreateNumber(day))) {
                return false;
            }
        }
        return true;
    }

    cJSON *dates = cJSON_AddArrayToObject(record, "dates");
    if (dates == NULL) {
        return false;
    }
    for (size_t i = 0; i < schedule->date_count; ++i) {
        char date[BELL_DATE_TEXT_CAPACITY];
        bell_date_format(schedule->dates[i], date);
        if (!append_item(dates, cJSON_CreateString(date))) {
            return false;
        }
    }
    return true;
}

static cJSON *schedule_to_json(const bell_schedule_t *schedule)
{
    cJSON *record = cJSON_CreateObject();
    char time[8];
    snprintf(time, sizeof(time), "%02u:%02u", schedule->hour, schedule->minute);
    bool weekly = schedule->type == BELL_SCHEDULE_WEEKLY;
    if (record == NULL || !cJSON_AddNumberToObject(record, "id", schedule->id) ||
        !cJSON_AddNumberToObject(record, "profile_id", schedule->profile_id) ||
        !cJSON_AddStringToObject(record, "name", schedule->name) ||
        !cJSON_AddStringToObject(record, "type", weekly ? "WEEKLY" : "DATES") ||
        !add_occurrences(record, schedule) || !cJSON_AddStringToObject(record, "time", time) ||
        !cJSON_AddNumberToObject(record, "duration", schedule->duration_ms) ||
        !cJSON_AddBoolToObject(record, "enabled", schedule->enabled)) {
        cJSON_Delete(record);
        return NULL;
    }
    return record;
}

cJSON *bell_schedule_list_to_json(const bell_schedule_t *items, size_t count)
{
    cJSON *array = cJSON_CreateArray();
    if (array == NULL) {
        return NULL;
    }
    for (size_t i = 0; i < count; ++i) {
        if (!append_item(array, schedule_to_json(&items[i]))) {
            cJSON_Delete(array);
            return NULL;
        }
    }
    return array;
}
