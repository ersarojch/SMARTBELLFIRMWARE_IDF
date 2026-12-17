#include "bell_schedule.h"

#include <inttypes.h>
#include <string.h>

#include "bell_json.h"
#include "bell_profiles_integration.h"
#include "bell_storage.h"
#include "esp_log.h"
#include "nvs.h"
#include "schedule_json.h"

typedef struct {
    size_t count;
    bell_schedule_t items[BELL_MAX_SCHEDULES];
} schedule_list_t;

typedef enum {
    SCHEDULE_ADD,
    SCHEDULE_UPDATE,
    SCHEDULE_DELETE,
    SCHEDULE_CLEAR,
} schedule_operation_t;

static const char *const TAG = "SCHEDULE";
static const char storage_namespace[] = "smartbell";
static const char schedule_key[] = "list";
static const char load_error[] = "Unable to load schedules from flash";
static const char write_error[] = "NVS write failed; old schedules kept in RAM";

// The timetable lock protects the published list, staging list and their NVS transaction.
static schedule_list_t live;
static schedule_list_t candidate;
static bool loaded;
static bool list_exists;
static bool write_blocked;
// cJSON recommends five extra bytes for preallocated printing.
static char payload[BELL_SCHEDULE_JSON_MAX_BYTES + 1 + 5];

static int find_schedule(const schedule_list_t *list, int32_t id)
{
    for (size_t i = 0; i < list->count; ++i) {
        if (list->items[i].id == id) {
            return (int)i;
        }
    }
    return -1;
}

static bell_schedule_t new_schedule(int32_t profile_id)
{
    return (bell_schedule_t){.profile_id = profile_id, .name = "Bell", .enabled = true};
}

static bool parse_list(const cJSON *root)
{
    if (!cJSON_IsArray(root)) {
        return false;
    }
    const cJSON *entry;
    cJSON_ArrayForEach(entry, root) {
        if (candidate.count == BELL_MAX_SCHEDULES) {
            ESP_LOGE(TAG, "Stored schedule count exceeds %d", BELL_MAX_SCHEDULES);
            return false;
        }
        // Older entries without a profile always belonged to Default, regardless of today's active profile.
        bell_schedule_t item = new_schedule(BELL_DEFAULT_PROFILE_ID);
        const char *error = schedule_apply_fields(entry, &item, true);
        if (error == NULL && find_schedule(&candidate, item.id) >= 0) {
            error = "Schedule ID already exists";
        }
        if (error != NULL) {
            ESP_LOGE(TAG, "Invalid stored schedule at index %u: %s", (unsigned)candidate.count, error);
            return false;
        }
        if (!bell_profiles_has_id_locked(item.profile_id)) {
            ESP_LOGW(TAG, "Stored schedule %" PRId32 " references missing profile %" PRId32,
                     item.id, item.profile_id);
        }
        candidate.items[candidate.count++] = item;
    }
    return true;
}

static esp_err_t load_list(void)
{
    candidate.count = 0;
    list_exists = false;
    bool exists;
    esp_err_t error = bell_storage_key_exists(storage_namespace, schedule_key, &exists);
    if (error != ESP_OK || !exists) {
        return error;
    }
    error = bell_storage_read_string(storage_namespace, schedule_key, payload, BELL_SCHEDULE_JSON_MAX_BYTES + 1);
    if (error == ESP_ERR_NVS_NOT_FOUND) {
        write_blocked = true;
        return ESP_ERR_INVALID_RESPONSE;
    }
    if (error != ESP_OK) {
        return error;
    }
    cJSON *root = bell_json_parse(payload, strlen(payload));
    bool valid = parse_list(root);
    cJSON_Delete(root);
    list_exists = valid;
    return valid ? ESP_OK : ESP_ERR_INVALID_RESPONSE;
}

static esp_err_t count_for_profile_locked(int32_t id, size_t *count)
{
    if (!loaded || write_blocked) {
        return ESP_ERR_INVALID_STATE;
    }
    *count = 0;
    for (size_t i = 0; i < live.count; ++i) {
        *count += live.items[i].profile_id == id;
    }
    return ESP_OK;
}

esp_err_t bell_schedule_load(void)
{
    if (!bell_timetable_lock()) {
        return ESP_FAIL;
    }
    if (write_blocked) {
        bell_timetable_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    loaded = false;
    bell_profiles_register_schedule_counts_locked(count_for_profile_locked);
    esp_err_t error = bell_profiles_active_id_locked() > 0 ? load_list() : ESP_ERR_INVALID_STATE;
    if (error == ESP_OK) {
        live = candidate;
        loaded = true;
        ESP_LOGI(TAG, "Loaded %u schedules, active profile %" PRId32, (unsigned)live.count,
                 bell_profiles_active_id_locked());
    } else {
        ESP_LOGE(TAG, "Unable to load schedules: %s", esp_err_to_name(error));
    }
    bell_timetable_unlock();
    return error;
}

static const char *save_candidate(void)
{
    cJSON *array = bell_schedule_list_to_json(candidate.items, candidate.count);
    if (array == NULL) {
        return "not enough RAM to serialize schedules";
    }
    bool fits = cJSON_PrintPreallocated(array, payload, sizeof(payload), false) &&
                strlen(payload) <= BELL_SCHEDULE_JSON_MAX_BYTES;
    cJSON_Delete(array);
    if (!fits) {
        return "schedule JSON exceeds 3500 bytes; delete some schedules/dates";
    }

    bell_storage_stage_t stage;
    esp_err_t error = bell_storage_write_string(storage_namespace, schedule_key, payload, &stage);
    if (error == ESP_OK) {
        list_exists = true;
        return NULL;
    }
    if (error == ESP_ERR_NVS_INVALID_STATE || stage == BELL_STORAGE_COMMIT ||
        (stage == BELL_STORAGE_WRITE && error != ESP_ERR_NVS_NOT_ENOUGH_SPACE &&
         error != ESP_ERR_NVS_VALUE_TOO_LONG)) {
        // The value may have changed on flash already. Keep the last known RAM state and require a reboot.
        write_blocked = true;
    }
    return stage == BELL_STORAGE_OPEN ? "cannot open ESP32 flash storage" : write_error;
}

static bool same_schedule(const bell_schedule_t *a, const bell_schedule_t *b)
{
    return a->id == b->id && a->profile_id == b->profile_id && strcmp(a->name, b->name) == 0 &&
           a->type == b->type && a->hour == b->hour && a->minute == b->minute &&
           a->duration_ms == b->duration_ms && a->enabled == b->enabled &&
           a->days_mask == b->days_mask && a->date_count == b->date_count &&
           memcmp(a->dates, b->dates, a->date_count * sizeof(a->dates[0])) == 0;
}

static bell_schedule_result_t stage_change(schedule_operation_t operation, int32_t id, const cJSON *fields,
                                           bool *changed)
{
    candidate = live;
    *changed = true;
    if (operation == SCHEDULE_CLEAR) {
        *changed = candidate.count > 0 || !list_exists;
        candidate.count = 0;
        return (bell_schedule_result_t){0};
    }

    int index = find_schedule(&candidate, id);
    if (operation != SCHEDULE_ADD && index < 0) {
        return (bell_schedule_result_t){.error = "Schedule ID not found", .include_id = true};
    }
    if (operation == SCHEDULE_DELETE) {
        --candidate.count;
        memmove(&candidate.items[index], &candidate.items[index + 1],
                (candidate.count - (size_t)index) * sizeof(candidate.items[0]));
        return (bell_schedule_result_t){0};
    }

    bool adding = operation == SCHEDULE_ADD;
    if (adding && index >= 0) {
        ESP_LOGW(TAG, "Duplicate schedule ID %" PRId32, id);
        return (bell_schedule_result_t){.error = "Schedule ID already exists", .include_id = true};
    }
    if (adding && candidate.count == BELL_MAX_SCHEDULES) {
        return (bell_schedule_result_t){.error = "Maximum 20 schedules reached"};
    }
#ifdef CONFIG_SMARTBELL_PROFILE_SCHEDULING
    const cJSON *profile_field, *expected;
    if (!bell_json_find_field(fields, "profile_id", &profile_field) ||
        !bell_json_find_field(fields, "expected_profile_id", &expected)) {
        return (bell_schedule_result_t){.error = "Invalid JSON command", .include_id = true};
    }
    bool scoped = bell_profiles_uses_explicit_schedule_scope_locked();
    if (adding && scoped && (profile_field == NULL || cJSON_IsNull(profile_field))) {
        return (bell_schedule_result_t){.error = "profile_id is required when profile activation periods are configured",
                                        .include_id = true};
    }
#endif
    bell_schedule_t item = adding ? new_schedule(bell_profiles_active_id_locked()) : candidate.items[index];
    const char *error = schedule_apply_fields(fields, &item, adding);
#ifdef CONFIG_SMARTBELL_PROFILE_SCHEDULING
    if (error == NULL && !adding) {
        int32_t owner = candidate.items[index].profile_id;
        if (expected != NULL && (!bell_json_is_int(expected) || expected->valueint <= 0)) {
            error = "expected_profile_id must be a positive integer";
        } else if (expected != NULL && expected->valueint != owner) {
            error = "Schedule no longer belongs to expected_profile_id";
        } else if (scoped && item.profile_id != owner && expected == NULL) {
            error = "Moving a schedule requires expected_profile_id when profile activation periods are configured";
        }
    }
#endif
    if (error == NULL && item.id != id) {
        error = "id must be a positive integer";
    }
    if (error == NULL && !bell_profiles_has_id_locked(item.profile_id)) {
        error = "Target profile does not exist";
    }
    if (error != NULL) {
        ESP_LOGW(TAG, "Invalid schedule configuration for %" PRId32 ": %s", id, error);
        return (bell_schedule_result_t){.error = error, .include_id = true};
    }
    if (adding) {
        candidate.items[candidate.count++] = item;
    } else {
        *changed = !same_schedule(&candidate.items[index], &item);
        candidate.items[index] = item;
    }
    return (bell_schedule_result_t){0};
}

static bell_schedule_result_t modify(schedule_operation_t operation, int32_t id, const cJSON *fields)
{
    if (operation != SCHEDULE_CLEAR && id <= 0) {
        return (bell_schedule_result_t){.error = "A positive id is required"};
    }
    if (!bell_timetable_lock()) {
        return (bell_schedule_result_t){.error = load_error};
    }
    bell_schedule_result_t result = {.error = load_error};
    if (loaded && bell_profiles_active_id_locked() > 0 && !bell_profiles_storage_stable_locked()) {
        result = (bell_schedule_result_t){.error = "Profile storage state uncertain; restart required",
                                         .include_id = id > 0};
    } else if (loaded && write_blocked) {
        result = (bell_schedule_result_t){.error = write_error, .include_id = id > 0, .save_failed = true};
    } else if (loaded && bell_profiles_active_id_locked() > 0) {
        bool changed;
        result = stage_change(operation, id, fields, &changed);
        if (result.error == NULL && changed) {
            const char *error = save_candidate();
            if (error != NULL) {
                ESP_LOGE(TAG, "Schedule save failed: %s", error);
                result = (bell_schedule_result_t){.error = error, .include_id = id > 0, .save_failed = true};
            } else {
                static const char *const actions[] = {"added", "updated", "deleted", "list cleared"};
                live = candidate;
                ESP_LOGI(TAG, "Schedule %s, %u stored", actions[operation], (unsigned)live.count);
            }
        }
    }
    bell_timetable_unlock();
    return result;
}

bell_schedule_result_t bell_schedule_add(int32_t id, const cJSON *fields)
{
    return modify(SCHEDULE_ADD, id, fields);
}

bell_schedule_result_t bell_schedule_update(int32_t id, const cJSON *fields)
{
    return modify(SCHEDULE_UPDATE, id, fields);
}

bell_schedule_result_t bell_schedule_delete(int32_t id)
{
    return modify(SCHEDULE_DELETE, id, NULL);
}

bell_schedule_result_t bell_schedule_clear(void)
{
    return modify(SCHEDULE_CLEAR, 0, NULL);
}

esp_err_t bell_schedule_get(int32_t id, bell_schedule_t *schedule)
{
    if (schedule == NULL || id <= 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!bell_timetable_lock()) {
        return ESP_FAIL;
    }
    esp_err_t error = ESP_ERR_INVALID_STATE;
    if (loaded && bell_profiles_active_id_locked() > 0) {
        int index = find_schedule(&live, id);
        error = index >= 0 ? ESP_OK : ESP_ERR_NOT_FOUND;
        if (index >= 0) {
            *schedule = live.items[index];
        }
    }
    bell_timetable_unlock();
    return error;
}

bell_schedule_result_t bell_schedule_get_all(bool all, const int32_t *profile_id, bell_schedule_snapshot_t *snapshot)
{
    if (snapshot == NULL || !bell_timetable_lock()) {
        return (bell_schedule_result_t){.error = load_error};
    }
    bell_schedule_result_t result = {.error = load_error};
    int32_t active_id = bell_profiles_active_id_locked();
    if (loaded && active_id > 0) {
        int32_t filter = profile_id != NULL ? *profile_id : active_id;
        if (!all && !bell_profiles_has_id_locked(filter)) {
            result = (bell_schedule_result_t){.error = "Profile not found", .include_id = filter > 0};
        } else {
            snapshot->active_profile_id = active_id;
            snapshot->profile_id = all ? 0 : filter;
            snapshot->count = 0;
            for (size_t i = 0; i < live.count; ++i) {
                if (all || live.items[i].profile_id == filter) {
                    snapshot->items[snapshot->count++] = live.items[i];
                }
            }
            result = (bell_schedule_result_t){0};
        }
    }
    bell_timetable_unlock();
    return result;
}

esp_err_t bell_schedule_count(size_t *count)
{
    if (count == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!bell_timetable_lock()) {
        return ESP_FAIL;
    }
    esp_err_t error = loaded && bell_profiles_active_id_locked() > 0 ? ESP_OK : ESP_ERR_INVALID_STATE;
    if (error == ESP_OK) {
        *count = live.count;
    }
    bell_timetable_unlock();
    return error;
}
