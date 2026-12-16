#include "bell_holidays.h"

#include <inttypes.h>
#include <string.h>

#include "bell_date.h"
#include "bell_json.h"
#include "bell_profiles_integration.h"
#include "bell_storage.h"
#include "esp_log.h"
#include "holiday_json.h"
#include "nvs.h"

typedef enum {
    HOLIDAY_ADD,
    HOLIDAY_UPDATE,
    HOLIDAY_DELETE,
    HOLIDAY_CLEAR,
} holiday_operation_t;

typedef struct {
    esp_err_t (*begin)(void);
    void (*end)(bool rules_changed);
} edit_observer_t;

static const char *const TAG = "HOLIDAYS";
static const char storage_namespace[] = "smartbell";
static const char holiday_key[] = "holidays";
static const char unavailable[] = "Unable to load holidays from flash";
static const char save_error[] = "Failed writing holidays to flash";
// All model state is protected by the existing timetable lock.
static bell_holidays_snapshot_t live;
static bell_holidays_snapshot_t candidate;
static bool loaded;
static bool list_exists;
static bool write_blocked;
static char payload[BELL_HOLIDAY_JSON_MAX_BYTES + 1 + 5];
static edit_observer_t edit_observer;

static int find_holiday(const bell_holidays_snapshot_t *list, int32_t id)
{
    for (size_t i = 0; i < list->count; ++i) {
        if (list->items[i].id == id) {
            return (int)i;
        }
    }
    return -1;
}

esp_err_t bell_holidays_observe_edits(esp_err_t (*begin)(void), void (*end)(bool))
{
    if (begin == NULL || end == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!bell_timetable_lock()) {
        return ESP_FAIL;
    }
    esp_err_t error = ESP_ERR_INVALID_STATE;
    if (edit_observer.begin == NULL || (edit_observer.begin == begin && edit_observer.end == end)) {
        edit_observer = (edit_observer_t){.begin = begin, .end = end};
        error = ESP_OK;
    }
    bell_timetable_unlock();
    return error;
}

static const char *parse_candidate(const cJSON *root)
{
    if (!cJSON_IsArray(root)) {
        return "Expected a holiday array";
    }
    const cJSON *item;
    cJSON_ArrayForEach(item, root) {
        if (candidate.count == BELL_MAX_HOLIDAYS) {
            return "Maximum 20 holiday records reached";
        }
        bell_holiday_t holiday = {.enabled = true};
        const char *error = holiday_apply_fields(item, &holiday, true);
        if (error != NULL) {
            return error;
        }
        if (find_holiday(&candidate, holiday.id) >= 0) {
            return "Holiday ID already exists";
        }
        candidate.items[candidate.count++] = holiday;
    }
    return NULL;
}

esp_err_t bell_holidays_load(void)
{
    if (!bell_timetable_lock()) {
        return ESP_FAIL;
    }
    if (write_blocked) {
        bell_timetable_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    loaded = false;
    list_exists = false;
    candidate.count = 0;
    bool exists;
    esp_err_t error = bell_storage_key_exists(storage_namespace, holiday_key, &exists);
    if (error == ESP_OK && exists) {
        error = bell_storage_read_string(storage_namespace, holiday_key, payload, BELL_HOLIDAY_JSON_MAX_BYTES + 1);
        if (error == ESP_ERR_NVS_NOT_FOUND) {
            // NVS 5.5 can invalidate an indexed string when the payload CRC fails.
            ESP_LOGE(TAG, "Holiday key found by NVS became unreadable");
            write_blocked = true;
            error = ESP_ERR_INVALID_RESPONSE;
        } else if (error == ESP_OK) {
            cJSON *root = bell_json_parse(payload, strlen(payload));
            const char *reason = parse_candidate(root);
            cJSON_Delete(root);
            if (reason != NULL) {
                ESP_LOGE(TAG, "Invalid stored holidays at record %u: %s", (unsigned)candidate.count, reason);
                error = ESP_ERR_INVALID_RESPONSE;
            } else {
                list_exists = true;
            }
        }
    }
    if (error == ESP_OK) {
        live = candidate;
        loaded = true;
        ESP_LOGI(TAG, "Loaded %u holiday/vacation records", (unsigned)live.count);
    } else {
        ESP_LOGE(TAG, "Holiday load failed: %s", esp_err_to_name(error));
    }
    bell_timetable_unlock();
    return error;
}

bool bell_holidays_ready(void)
{
    if (!bell_timetable_lock()) {
        return false;
    }
    bool ready = loaded && !write_blocked;
    bell_timetable_unlock();
    return ready;
}

static bool contains_date(const bell_holiday_t *holiday, uint32_t date)
{
    for (uint8_t i = 0; i < holiday->date_count; ++i) {
        if (holiday->dates[i] == date) {
            return true;
        }
    }
    return false;
}

bell_holidays_eligibility_t bell_holidays_check_date(uint32_t date)
{
    if (!bell_date_key_valid(date) || !bell_timetable_lock()) {
        return BELL_HOLIDAYS_UNAVAILABLE;
    }
    bell_holidays_eligibility_t result = BELL_HOLIDAYS_UNAVAILABLE;
    if (loaded && !write_blocked) {
        result = BELL_HOLIDAYS_ALLOWED;
        for (size_t i = 0; i < live.count; ++i) {
            const bell_holiday_t *holiday = &live.items[i];
            if (!holiday->enabled) {
                continue;
            }
            if (holiday->type == BELL_VACATION && date >= holiday->start_date && date <= holiday->end_date) {
                result = BELL_HOLIDAYS_BLOCKED_VACATION;
                break;
            }
            if (holiday->type == BELL_HOLIDAY && contains_date(holiday, date)) {
                result = BELL_HOLIDAYS_BLOCKED_HOLIDAY;
                break;
            }
        }
    }
    bell_timetable_unlock();
    return result;
}

static const char *save_candidate(void)
{
    cJSON *array = bell_holidays_list_to_json(&candidate);
    if (array == NULL) {
        return "Insufficient RAM serializing holidays";
    }
    bool fits = cJSON_PrintPreallocated(array, payload, sizeof(payload), false) &&
                strlen(payload) <= BELL_HOLIDAY_JSON_MAX_BYTES;
    cJSON_Delete(array);
    if (!fits) {
        return "Holiday JSON exceeds 3500 bytes";
    }

    bell_storage_stage_t stage;
    esp_err_t error = bell_storage_write_string(storage_namespace, holiday_key, payload, &stage);
    if (error == ESP_OK) {
        list_exists = true;
        return NULL;
    }
    if (error == ESP_ERR_NVS_INVALID_STATE || stage == BELL_STORAGE_COMMIT ||
        (stage == BELL_STORAGE_WRITE && error != ESP_ERR_NVS_NOT_ENOUGH_SPACE &&
         error != ESP_ERR_NVS_VALUE_TOO_LONG)) {
        // Keep the prior RAM snapshot for inspection, with eligibility closed until reboot.
        write_blocked = true;
    }
    return stage == BELL_STORAGE_OPEN ? "Cannot open flash for holidays" : save_error;
}

static bool same_holiday(const bell_holiday_t *a, const bell_holiday_t *b)
{
    return a->type == b->type && a->enabled == b->enabled && strcmp(a->name, b->name) == 0 &&
           a->start_date == b->start_date && a->end_date == b->end_date && a->date_count == b->date_count &&
           memcmp(a->dates, b->dates, a->date_count * sizeof(a->dates[0])) == 0;
}

static bell_holidays_result_t stage_change(holiday_operation_t operation, int32_t id, const cJSON *fields,
                                           bool *changed)
{
    candidate = live;
    *changed = true;
    if (operation == HOLIDAY_CLEAR) {
        *changed = candidate.count > 0 || !list_exists;
        candidate.count = 0;
        return (bell_holidays_result_t){0};
    }
    int index = find_holiday(&candidate, id);
    bool adding = operation == HOLIDAY_ADD;
    if (adding && index >= 0) {
        return (bell_holidays_result_t){.error = "Holiday ID already exists", .include_id = true};
    }
    if (adding && candidate.count == BELL_MAX_HOLIDAYS) {
        return (bell_holidays_result_t){.error = "Maximum 20 holiday records reached"};
    }
    if (!adding && index < 0) {
        return (bell_holidays_result_t){.error = "Holiday not found", .include_id = true};
    }
    if (operation == HOLIDAY_DELETE) {
        --candidate.count;
        memmove(&candidate.items[index], &candidate.items[index + 1],
                (candidate.count - (size_t)index) * sizeof(candidate.items[0]));
        return (bell_holidays_result_t){0};
    }

    bell_holiday_t holiday = adding ? (bell_holiday_t){.enabled = true} : candidate.items[index];
    const char *error = holiday_apply_fields(fields, &holiday, adding);
    if (error == NULL && holiday.id != id) {
        error = "New holiday needs positive id, name and type";
    }
    if (error != NULL) {
        return (bell_holidays_result_t){.error = error, .include_id = true};
    }
    if (adding) {
        candidate.items[candidate.count++] = holiday;
    } else {
        *changed = !same_holiday(&candidate.items[index], &holiday);
        candidate.items[index] = holiday;
    }
    return (bell_holidays_result_t){0};
}

static bell_holidays_result_t modify(holiday_operation_t operation, int32_t id, const cJSON *fields)
{
    if (operation != HOLIDAY_CLEAR && id <= 0) {
        return (bell_holidays_result_t){.error = "A positive holiday id is required"};
    }
    bell_holidays_result_t result = {.error = unavailable, .include_id = id > 0};
    if (!bell_timetable_lock()) {
        return result;
    }
    edit_observer_t observer = edit_observer;
    bell_timetable_unlock();
    if (observer.begin != NULL && observer.begin() != ESP_OK) {
        return (bell_holidays_result_t){.error = "Scheduler unavailable", .include_id = id > 0};
    }

    bool rules_changed = false;
    bool committed = false;
    const char *failed_save = NULL;
    if (bell_timetable_lock()) {
        if (loaded && write_blocked) {
            result = (bell_holidays_result_t){.error = save_error, .include_id = id > 0, .save_failed = true};
        } else if (loaded) {
            bool changed;
            result = stage_change(operation, id, fields, &changed);
            if (result.error == NULL) {
                const char *error = changed ? save_candidate() : NULL;
                if (error == NULL) {
                    live = candidate;
                    committed = changed;
                    // Arduino resets automatic ringing after any successful holiday command.
                    rules_changed = true;
                } else {
                    rules_changed = write_blocked;
                    failed_save = error;
                    result = (bell_holidays_result_t){.error = error, .include_id = id > 0, .save_failed = true};
                }
            }
        }
        bell_timetable_unlock();
    }
    if (observer.end != NULL) {
        observer.end(rules_changed);
    }
    if (committed) {
        if (operation == HOLIDAY_CLEAR) {
            ESP_LOGI(TAG, "Holiday/vacation list cleared and committed");
        } else {
            static const char *const actions[] = {"added", "updated", "deleted"};
            ESP_LOGI(TAG, "Holiday/vacation %" PRId32 " %s and committed", id, actions[operation]);
        }
    } else if (failed_save != NULL) {
        ESP_LOGE(TAG, "Holiday save failed: %s", failed_save);
    } else if (result.error != NULL && !result.save_failed) {
        ESP_LOGW(TAG, "Holiday request rejected: %s", result.error);
    }
    return result;
}

bell_holidays_result_t bell_holidays_add(int32_t id, const cJSON *fields)
{
    return modify(HOLIDAY_ADD, id, fields);
}

bell_holidays_result_t bell_holidays_update(int32_t id, const cJSON *fields)
{
    return modify(HOLIDAY_UPDATE, id, fields);
}

bell_holidays_result_t bell_holidays_delete(int32_t id)
{
    return modify(HOLIDAY_DELETE, id, NULL);
}

bell_holidays_result_t bell_holidays_clear(void)
{
    return modify(HOLIDAY_CLEAR, 0, NULL);
}

esp_err_t bell_holidays_get(int32_t id, bell_holiday_t *holiday)
{
    if (id <= 0 || holiday == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!bell_timetable_lock()) {
        return ESP_FAIL;
    }
    esp_err_t error = ESP_ERR_INVALID_STATE;
    if (loaded) {
        int index = find_holiday(&live, id);
        error = index >= 0 ? ESP_OK : ESP_ERR_NOT_FOUND;
        if (index >= 0) {
            *holiday = live.items[index];
        }
    }
    bell_timetable_unlock();
    return error;
}

esp_err_t bell_holidays_get_all(bell_holidays_snapshot_t *snapshot)
{
    if (snapshot == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!bell_timetable_lock()) {
        return ESP_FAIL;
    }
    esp_err_t error = loaded ? ESP_OK : ESP_ERR_INVALID_STATE;
    if (loaded) {
        snapshot->count = live.count;
        memcpy(snapshot->items, live.items, live.count * sizeof(live.items[0]));
    }
    bell_timetable_unlock();
    return error;
}
