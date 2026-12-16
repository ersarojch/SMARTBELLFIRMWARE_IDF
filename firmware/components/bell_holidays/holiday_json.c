#include "holiday_json.h"

#include <string.h>

#include "bell_date.h"
#include "bell_json.h"

typedef struct {
    const cJSON *id;
    const cJSON *type;
    const cJSON *name;
    const cJSON *enabled;
    const cJSON *dates;
    const cJSON *start;
    const cJSON *end;
} holiday_fields_t;

static bool read_fields(const cJSON *object, holiday_fields_t *fields)
{
    return cJSON_IsObject(object) &&
           bell_json_find_field(object, "id", &fields->id) &&
           bell_json_find_field(object, "type", &fields->type) &&
           bell_json_find_field(object, "name", &fields->name) &&
           bell_json_find_field(object, "enabled", &fields->enabled) &&
           bell_json_find_field(object, "dates", &fields->dates) &&
           bell_json_find_field(object, "start_date", &fields->start) &&
           bell_json_find_field(object, "end_date", &fields->end);
}

static bool present(const cJSON *field)
{
    return field != NULL && !cJSON_IsNull(field);
}

static bool parse_date_field(const cJSON *field, uint32_t *key)
{
    return cJSON_IsString(field) && bell_date_parse(field->valuestring, key);
}

static const char *apply_dates(const holiday_fields_t *fields, bell_holiday_t *holiday)
{
    if (present(fields->start) || present(fields->end)) {
        return "HOLIDAY requires dates, not start_date/end_date";
    }
    if (present(fields->dates)) {
        if (!cJSON_IsArray(fields->dates)) {
            return "dates must be an array";
        }
        holiday->date_count = 0;
        memset(holiday->dates, 0, sizeof(holiday->dates));
        const cJSON *item;
        cJSON_ArrayForEach(item, fields->dates) {
            uint32_t date;
            if (!parse_date_field(item, &date)) {
                return "Invalid date; use YYYY-MM-DD (2000..2099)";
            }
            size_t i = 0;
            while (i < holiday->date_count && holiday->dates[i] != date) {
                ++i;
            }
            if (i < holiday->date_count) {
                continue;
            }
            if (holiday->date_count == BELL_MAX_HOLIDAY_DATES) {
                return "Maximum 10 dates per holiday";
            }
            holiday->dates[holiday->date_count++] = date;
        }
    }
    return holiday->date_count == 0 ? "HOLIDAY needs at least one date" : NULL;
}

static const char *apply_range(const holiday_fields_t *fields, bell_holiday_t *holiday)
{
    if (present(fields->dates)) {
        return "VACATION requires start_date/end_date, not dates";
    }
    if (present(fields->start) && !parse_date_field(fields->start, &holiday->start_date)) {
        return "Invalid start_date YYYY-MM-DD";
    }
    if (present(fields->end) && !parse_date_field(fields->end, &holiday->end_date)) {
        return "Invalid end_date YYYY-MM-DD";
    }
    return holiday->start_date == 0 || holiday->end_date == 0 || holiday->start_date > holiday->end_date ?
           "VACATION needs valid start_date <= end_date" : NULL;
}

const char *holiday_apply_fields(const cJSON *object, bell_holiday_t *holiday, bool adding)
{
    holiday_fields_t fields;
    if (!read_fields(object, &fields)) {
        return "Invalid JSON command";
    }
    if (adding) {
        if (!bell_json_is_int(fields.id) || fields.id->valueint <= 0 ||
            !cJSON_IsString(fields.type) || !cJSON_IsString(fields.name)) {
            return "New holiday needs positive id, name and type";
        }
        holiday->id = fields.id->valueint;
    }
    if (present(fields.type)) {
        if (!cJSON_IsString(fields.type)) {
            return "type must be HOLIDAY or VACATION";
        }
        bell_holiday_type_t type;
        if (strcmp(fields.type->valuestring, "HOLIDAY") == 0) {
            type = BELL_HOLIDAY;
        } else if (strcmp(fields.type->valuestring, "VACATION") == 0) {
            type = BELL_VACATION;
        } else {
            return "type must be HOLIDAY or VACATION";
        }
        if (holiday->type != type) {
            holiday->type = type;
            holiday->date_count = 0;
            holiday->start_date = 0;
            holiday->end_date = 0;
            memset(holiday->dates, 0, sizeof(holiday->dates));
        }
    }
    if (present(fields.name)) {
        if (!cJSON_IsString(fields.name)) {
            return "name must be text";
        }
        size_t length = strlen(fields.name->valuestring);
        if (length == 0 || length > BELL_HOLIDAY_NAME_BYTES) {
            return "Holiday name must be 1..24 bytes";
        }
        memcpy(holiday->name, fields.name->valuestring, length + 1);
    }
    if (present(fields.enabled)) {
        if (!cJSON_IsBool(fields.enabled)) {
            return "enabled must be boolean";
        }
        holiday->enabled = cJSON_IsTrue(fields.enabled);
    }
    return holiday->type == BELL_HOLIDAY ? apply_dates(&fields, holiday) : apply_range(&fields, holiday);
}

static bool add_dates(cJSON *item, const bell_holiday_t *holiday)
{
    char text[BELL_DATE_TEXT_CAPACITY];
    if (holiday->type == BELL_VACATION) {
        bell_date_format(holiday->start_date, text);
        if (cJSON_AddStringToObject(item, "start_date", text) == NULL) {
            return false;
        }
        bell_date_format(holiday->end_date, text);
        return cJSON_AddStringToObject(item, "end_date", text) != NULL;
    }
    cJSON *dates = cJSON_AddArrayToObject(item, "dates");
    if (dates == NULL) {
        return false;
    }
    for (size_t i = 0; i < holiday->date_count; ++i) {
        bell_date_format(holiday->dates[i], text);
        cJSON *date = cJSON_CreateString(text);
        if (date == NULL || !cJSON_AddItemToArray(dates, date)) {
            cJSON_Delete(date);
            return false;
        }
    }
    return true;
}

cJSON *bell_holidays_list_to_json(const bell_holidays_snapshot_t *snapshot)
{
    cJSON *array = cJSON_CreateArray();
    if (array == NULL) {
        return NULL;
    }
    for (size_t i = 0; i < snapshot->count; ++i) {
        const bell_holiday_t *holiday = &snapshot->items[i];
        cJSON *item = cJSON_CreateObject();
        if (item == NULL || !cJSON_AddNumberToObject(item, "id", holiday->id) ||
            !cJSON_AddStringToObject(item, "name", holiday->name) ||
            !cJSON_AddStringToObject(item, "type", holiday->type == BELL_HOLIDAY ? "HOLIDAY" : "VACATION") ||
            !add_dates(item, holiday) || !cJSON_AddBoolToObject(item, "enabled", holiday->enabled) ||
            !cJSON_AddItemToArray(array, item)) {
            cJSON_Delete(item);
            cJSON_Delete(array);
            return NULL;
        }
    }
    return array;
}
