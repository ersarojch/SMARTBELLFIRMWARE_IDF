#include "sdkconfig.h"

#ifdef CONFIG_SMARTBELL_PROFILE_SCHEDULING

#include "bell_profile_scheduler.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "bell_date.h"
#include "bell_json.h"
#include "bell_profiles_integration.h"
#include "bell_storage.h"
#include "esp_log.h"
#include "nvs.h"

enum {
    STORAGE_VERSION = 1,
    STORED_PERIODS = 32,
    STORAGE_BYTES = 32 + STORED_PERIODS * 64,
    SECONDS_PER_DAY = 86400,
};
_Static_assert(CONFIG_SMARTBELL_PROFILE_SCHEDULE_LIMIT >= 1 && CONFIG_SMARTBELL_PROFILE_SCHEDULE_LIMIT <= STORED_PERIODS,
               "Invalid profile period capacity");
_Static_assert((int)STORAGE_BYTES <= (int)BELL_BLE_MAX_JSON_BYTES && STORAGE_BYTES + 1 <= 4000,
               "Profile periods must fit the existing JSON and NVS limits");

typedef struct {
    int32_t last_id;
    size_t count;
    bell_profile_schedule_t periods[STORED_PERIODS];
} profile_plan_t;

typedef struct {
    const bell_profile_schedule_t *current;
    const bell_profile_schedule_t *next;
    size_t enabled;
} selection_t;

static const char *const TAG = "PROFILE_SCHEDULER";
static const char storage_namespace[] = "smartbell";
static const char storage_key[] = "profile_sched";
static const char unavailable[] = "Profile activation storage unavailable";
static profile_plan_t live, candidate;
static char payload[STORAGE_BYTES + 1];
static bool loaded, write_blocked, rtc_valid;
static rtc_datetime_t sampled_time;
static int32_t active_activation_id;

static int compare(bell_profile_schedule_time_t a, bell_profile_schedule_time_t b)
{
    if (a.date != b.date) {
        return a.date < b.date ? -1 : 1;
    }
    return (a.second > b.second) - (a.second < b.second);
}

static bool valid_time(bell_profile_schedule_time_t time)
{
    return bell_date_key_valid(time.date) && time.second < SECONDS_PER_DAY;
}

static bell_profile_schedule_time_t sample_key(const rtc_datetime_t *time)
{
    return (bell_profile_schedule_time_t){
        .date = (uint32_t)time->year * 10000 + time->month * 100U + time->day,
        .second = time->hour * 3600U + time->minute * 60U + time->second,
    };
}

static bool ready_locked(void)
{
    return loaded && !write_blocked && bell_profiles_storage_stable_locked();
}

static selection_t select_locked(void)
{
    selection_t result = {0};
    bell_profile_schedule_time_t now = sample_key(&sampled_time);
    for (size_t i = 0; i < live.count; ++i) {
        const bell_profile_schedule_t *period = &live.periods[i];
        if (!period->enabled) {
            continue;
        }
        ++result.enabled;
        const bell_profile_t *profile = bell_profiles_find_locked(period->profile_id);
        if (!rtc_valid || profile == NULL || !profile->enabled) {
            continue;
        }
        if (compare(now, period->start) >= 0) {
            if (compare(now, period->end) < 0) {
                result.current = period;
            }
        } else if (result.next == NULL || compare(period->start, result.next->start) < 0) {
            result.next = period;
        }
    }
    return result;
}

static void publish_locked(void)
{
    bool ready = ready_locked();
    const bell_profile_schedule_t *period = ready ? select_locked().current : NULL;
    int32_t id = period == NULL ? 0 : period->id;
    int32_t profile_id = period == NULL ? 0 : period->profile_id;
    bell_profiles_publish_selection_locked(profile_id, ready, live.count > 0);
#ifdef CONFIG_SMARTBELL_PROFILE_SCHEDULE_LOGS
    if (id != active_activation_id) {
        const bell_profile_t *profile = bell_profiles_find_locked(bell_profiles_active_id_locked());
        if (profile != NULL) {
            if (id > 0) {
                ESP_LOGI(TAG, "Scheduled profile activated = %s (activation %" PRId32 ")", profile->name, id);
            } else {
                ESP_LOGI(TAG, "Default profile restored = %s", profile->name);
            }
        }
    }
#endif
    active_activation_id = id;
}

static bool referenced_locked(int32_t id)
{
    for (size_t i = 0; i < live.count; ++i) {
        if (live.periods[i].profile_id == id) {
            return true;
        }
    }
    return false;
}

static bool overlaps(const profile_plan_t *plan, const bell_profile_schedule_t *period)
{
    if (period->enabled) {
        for (size_t i = 0; i < plan->count; ++i) {
            const bell_profile_schedule_t *other = &plan->periods[i];
            if (other->enabled && other->id != period->id &&
                compare(period->start, other->end) < 0 && compare(other->start, period->end) < 0) {
                return true;
            }
        }
    }
    return false;
}

static bool parse_plan(const cJSON *root)
{
    if (!cJSON_IsArray(root) || cJSON_GetArraySize(root) != 3) {
        return false;
    }
    const cJSON *version = root->child;
    const cJSON *last = version->next;
    const cJSON *array = last->next;
    if (!bell_json_is_int(version) || version->valueint != STORAGE_VERSION ||
        !bell_json_is_int(last) || last->valueint < 0 || !cJSON_IsArray(array)) {
        return false;
    }

    candidate.count = 0;
    candidate.last_id = last->valueint;
    int32_t previous_id = 0;
    const cJSON *row;
    cJSON_ArrayForEach(row, array) {
        if (candidate.count == STORED_PERIODS || !cJSON_IsArray(row) || cJSON_GetArraySize(row) != 7) {
            return false;
        }
        int32_t values[6];
        const cJSON *field = row->child;
        for (size_t i = 0; i < sizeof(values) / sizeof(values[0]); ++i, field = field->next) {
            if (!bell_json_is_int(field) || field->valueint < 0) {
                return false;
            }
            values[i] = field->valueint;
        }
        bell_profile_schedule_t period = {.id = values[0], .profile_id = values[1],
            .start = {(uint32_t)values[2], (uint32_t)values[3]},
            .end = {(uint32_t)values[4], (uint32_t)values[5]}, .enabled = cJSON_IsTrue(field)};
        if (!cJSON_IsBool(field) || period.id <= previous_id || period.id > candidate.last_id ||
            !bell_profiles_has_id_locked(period.profile_id) || !valid_time(period.start) ||
            !valid_time(period.end) || compare(period.start, period.end) >= 0 || overlaps(&candidate, &period)) {
            return false;
        }
        candidate.periods[candidate.count++] = period;
        previous_id = period.id;
    }
    return true;
}

esp_err_t bell_profile_scheduler_load(void)
{
    if (!bell_timetable_lock()) {
        return ESP_FAIL;
    }
    bell_profiles_register_activation_references_locked(referenced_locked);
    esp_err_t error = ESP_ERR_INVALID_STATE;
    if (!write_blocked && bell_profiles_storage_stable_locked()) {
        bool exists;
        error = bell_storage_key_exists(storage_namespace, storage_key, &exists);
        if (error == ESP_OK && exists) {
            error = bell_storage_read_string(storage_namespace, storage_key, payload, sizeof(payload));
            if (error == ESP_OK) {
                cJSON *root = bell_json_parse(payload, strlen(payload));
                error = parse_plan(root) ? ESP_OK : ESP_ERR_INVALID_RESPONSE;
                cJSON_Delete(root);
            } else if (error == ESP_ERR_NVS_NOT_FOUND) {
                error = ESP_ERR_INVALID_RESPONSE;
            }
        } else if (error == ESP_OK) {
            candidate.count = 0;
            candidate.last_id = 0;
        }
    }
    rtc_valid = false;
    loaded = error == ESP_OK;
    if (loaded) {
        live = candidate;
#ifdef CONFIG_SMARTBELL_PROFILE_SCHEDULE_LOGS
        const bell_profile_t *profile = bell_profiles_find_locked(bell_profiles_default_id_locked());
        ESP_LOGI(TAG, "Loaded %u activation periods", (unsigned)live.count);
        if (profile != NULL) {
            ESP_LOGI(TAG, "Default profile = %s", profile->name);
        }
#endif
    } else {
        write_blocked = true;
        ESP_LOGE(TAG, "Profile activation load failed: %s", esp_err_to_name(error));
    }
    publish_locked();
    bell_timetable_unlock();
    return error;
}

bool bell_profile_scheduler_sample(const rtc_datetime_t *time)
{
    if (!bell_timetable_lock()) {
        return false;
    }
    rtc_valid = time != NULL && time->hour < 24 && time->minute < 60 && time->second < 60 &&
                valid_time(sample_key(time));
    if (rtc_valid) {
        sampled_time = *time;
    }
    publish_locked();
    bool ready = ready_locked();
    bell_timetable_unlock();
    return ready;
}

static const char *save_plan(void)
{
    int prefix = snprintf(payload, sizeof(payload), "[%d,%" PRId32 ",[", STORAGE_VERSION, candidate.last_id);
    if (prefix < 0 || (size_t)prefix >= sizeof(payload)) {
        return "Profile activation data exceeds storage limit";
    }
    size_t length = (size_t)prefix;
    for (size_t i = 0; i < candidate.count; ++i) {
        const bell_profile_schedule_t *p = &candidate.periods[i];
        size_t left = sizeof(payload) - length;
        int written = snprintf(payload + length, left,
                               "%s[%" PRId32 ",%" PRId32 ",%" PRIu32 ",%" PRIu32 ",%" PRIu32 ",%" PRIu32 ",%s]",
                               i == 0 ? "" : ",", p->id, p->profile_id, p->start.date, p->start.second,
                               p->end.date, p->end.second, p->enabled ? "true" : "false");
        if (written < 0 || (size_t)written >= left) {
            return "Profile activation data exceeds storage limit";
        }
        length += (size_t)written;
    }
    if (sizeof(payload) - length < sizeof("]]")) {
        return "Profile activation data exceeds storage limit";
    }
    memcpy(payload + length, "]]", sizeof("]]"));
    esp_err_t error = bell_storage_check_string_capacity(length + sizeof("]]"));
    if (error == ESP_ERR_NVS_NOT_ENOUGH_SPACE) {
        return "Not enough NVS space for profile activation periods";
    }
    if (error != ESP_OK) {
        return "Unable to check NVS space for profile activation periods";
    }
    bell_storage_stage_t stage;
    error = bell_storage_write_string(storage_namespace, storage_key, payload, &stage);
    if (error == ESP_OK) {
        return NULL;
    }
    if (error == ESP_ERR_NVS_NOT_ENOUGH_SPACE && stage != BELL_STORAGE_COMMIT) {
        return "Not enough NVS space for profile activation periods";
    }
    if (stage != BELL_STORAGE_OPEN || error == ESP_ERR_NVS_INVALID_STATE) {
        write_blocked = true;
    }
    return "Unable to save profile activation periods to flash";
}

static int find_locked(int32_t id)
{
    for (size_t i = 0; i < live.count; ++i) {
        if (live.periods[i].id == id) {
            return (int)i;
        }
    }
    return -1;
}

static const char *stage_edit(bell_profile_schedule_edit_t edit, int32_t id,
                              const bell_profile_schedule_patch_t *patch, bool *changed)
{
    bool adding = edit == BELL_PROFILE_SCHEDULE_ADD;
    int index = adding ? (int)live.count : find_locked(id);
    if (index < 0) {
        return "Profile activation ID not found";
    }
    if (adding && live.count >= CONFIG_SMARTBELL_PROFILE_SCHEDULE_LIMIT) {
        return "Maximum profile activation records reached";
    }
    if (adding && live.last_id == INT32_MAX) {
        return "Profile activation IDs exhausted";
    }
    candidate = live;
    *changed = true;
    if (edit == BELL_PROFILE_SCHEDULE_DELETE) {
        --candidate.count;
        memmove(&candidate.periods[index], &candidate.periods[index + 1],
                (candidate.count - (size_t)index) * sizeof(candidate.periods[0]));
        return NULL;
    }
    if (patch == NULL || (adding && (patch->fields & BELL_PROFILE_SCHEDULE_REQUIRED) != BELL_PROFILE_SCHEDULE_REQUIRED)) {
        return "Profile and both date/time endpoints are required";
    }
    bell_profile_schedule_t period = adding ? (bell_profile_schedule_t){.id = live.last_id + 1, .enabled = true}
                                            : live.periods[index];
    const bell_profile_schedule_t *values = &patch->period;
    if (patch->fields & BELL_PROFILE_SCHEDULE_PROFILE) period.profile_id = values->profile_id;
    if (patch->fields & BELL_PROFILE_SCHEDULE_START_DATE) period.start.date = values->start.date;
    if (patch->fields & BELL_PROFILE_SCHEDULE_START_TIME) period.start.second = values->start.second;
    if (patch->fields & BELL_PROFILE_SCHEDULE_END_DATE) period.end.date = values->end.date;
    if (patch->fields & BELL_PROFILE_SCHEDULE_END_TIME) period.end.second = values->end.second;
    if (patch->fields & BELL_PROFILE_SCHEDULE_ENABLED) period.enabled = values->enabled;
    if (!bell_profiles_has_id_locked(period.profile_id)) {
        return "Profile not found";
    }
    if (!valid_time(period.start) || !valid_time(period.end)) {
        return "Invalid profile activation date or time";
    }
    if (compare(period.start, period.end) >= 0) {
        return "Profile activation end must be later than start";
    }
    if (overlaps(&live, &period)) {
#ifdef CONFIG_SMARTBELL_PROFILE_SCHEDULE_LOGS
        ESP_LOGI(TAG, "Overlapping activation rejected");
#endif
        return "Overlapping enabled profile activation period";
    }
    if (adding) {
        ++candidate.count;
        candidate.last_id = period.id;
    } else {
        const bell_profile_schedule_t *original = &live.periods[index];
        *changed = period.profile_id != original->profile_id || period.enabled != original->enabled ||
                   compare(period.start, original->start) != 0 || compare(period.end, original->end) != 0;
    }
    candidate.periods[index] = period;
    return NULL;
}

bell_profile_schedule_result_t bell_profile_scheduler_edit(bell_profile_schedule_edit_t edit, int32_t id,
                                                           const bell_profile_schedule_patch_t *patch)
{
    bell_profile_schedule_result_t result = {.error = unavailable, .id = id};
    if (edit < BELL_PROFILE_SCHEDULE_ADD || edit > BELL_PROFILE_SCHEDULE_DELETE ||
        (edit != BELL_PROFILE_SCHEDULE_ADD && id <= 0) ||
        (edit == BELL_PROFILE_SCHEDULE_ENABLE && (patch == NULL || patch->fields != BELL_PROFILE_SCHEDULE_ENABLED))) {
        result.error = "Invalid profile activation edit";
        return result;
    }
    if (!bell_timetable_lock()) {
        return result;
    }
    if (ready_locked()) {
        bool changed;
        result.error = stage_edit(edit, id, patch, &changed);
        if (result.error == NULL && changed) {
            result.error = save_plan();
            if (result.error == NULL) {
                live = candidate;
                result.id = edit == BELL_PROFILE_SCHEDULE_ADD ? live.last_id : id;
                result.reevaluate = true;
            } else if (write_blocked) {
                result.reevaluate = true;
            }
            publish_locked();
        }
    }
    bell_timetable_unlock();
    return result;
}

esp_err_t bell_profile_scheduler_default(bell_profile_t *profile)
{
    if (profile == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!bell_timetable_lock()) {
        return ESP_FAIL;
    }
    const bell_profile_t *stored = bell_profiles_find_locked(bell_profiles_default_id_locked());
    esp_err_t error = stored != NULL ? ESP_OK : ESP_ERR_INVALID_STATE;
    if (stored != NULL) {
        *profile = *stored;
    }
    bell_timetable_unlock();
    return error;
}

esp_err_t bell_profile_scheduler_status(bell_profile_scheduler_status_t *status)
{
    if (status == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!bell_timetable_lock()) {
        return ESP_FAIL;
    }
    esp_err_t error = ESP_ERR_INVALID_STATE;
    if (ready_locked()) {
        const bell_profile_t *fallback = bell_profiles_find_locked(bell_profiles_default_id_locked());
        const bell_profile_t *effective = bell_profiles_find_locked(bell_profiles_active_id_locked());
        if (fallback != NULL && effective != NULL) {
            selection_t selection = select_locked();
            *status = (bell_profile_scheduler_status_t){.now = sampled_time, .rtc_valid = rtc_valid,
                .default_id = fallback->id, .effective_id = effective->id,
                .total = live.count, .enabled = selection.enabled};
            memcpy(status->default_name, fallback->name, sizeof(status->default_name));
            memcpy(status->effective_name, effective->name, sizeof(status->effective_name));
            int current_index = active_activation_id > 0 ? find_locked(active_activation_id) : -1;
            if (current_index >= 0) {
                status->current = live.periods[current_index];
            }
            if (selection.next != NULL) {
                status->next = *selection.next;
            }
            error = ESP_OK;
        }
    }
    bell_timetable_unlock();
    return error;
}

esp_err_t bell_profile_scheduler_get(int32_t id, bell_profile_schedule_t *period)
{
    if (id <= 0 || period == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!bell_timetable_lock()) {
        return ESP_FAIL;
    }
    esp_err_t error = ESP_ERR_INVALID_STATE;
    if (ready_locked()) {
        int index = find_locked(id);
        error = index < 0 ? ESP_ERR_NOT_FOUND : ESP_OK;
        if (index >= 0) {
            *period = live.periods[index];
        }
    }
    bell_timetable_unlock();
    return error;
}

esp_err_t bell_profile_scheduler_list(int32_t after_id, bell_profile_schedule_t *items, size_t limit,
                                     size_t *count, size_t *total, int32_t *next_after_id)
{
    if (after_id < 0 || items == NULL || limit == 0 || limit > BELL_PROFILE_SCHEDULE_PAGE_SIZE ||
        count == NULL || total == NULL || next_after_id == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!bell_timetable_lock()) {
        return ESP_FAIL;
    }
    bool ready = ready_locked();
    if (ready) {
        *count = 0;
        *total = live.count;
        *next_after_id = 0;
        for (size_t i = 0; i < live.count; ++i) {
            if (live.periods[i].id <= after_id) {
                continue;
            }
            if (*count == limit) {
                *next_after_id = items[*count - 1].id;
                break;
            }
            items[(*count)++] = live.periods[i];
        }
    }
    bell_timetable_unlock();
    return ready ? ESP_OK : ESP_ERR_INVALID_STATE;
}

#endif
