#include "bell_profiles_integration.h"

#include <inttypes.h>
#include <pthread.h>
#include <string.h>

#include "bell_json.h"
#include "bell_storage.h"
#include "esp_log.h"
#include "nvs.h"

typedef struct {
    int32_t default_id;
    size_t count;
    bell_profile_t items[BELL_MAX_PROFILES];
} profile_list_t;

typedef enum {
    PROFILE_ADD,
    PROFILE_UPDATE,
    PROFILE_DELETE,
    PROFILE_ACTIVATE,
    PROFILE_SET_DEFAULT,
} profile_operation_t;

typedef struct {
    esp_err_t (*begin)(void);
    void (*end)(bell_profiles_change_t change);
} edit_observer_t;

static const char *const TAG = "PROFILES";
static const char unavailable[] = "Unable to load profiles from flash";
static const char save_error[] = "Could not save profiles to flash";
static const char storage_namespace[] = "smartbell";
static const char profile_key[] = "profiles";
static pthread_mutex_t timetable_mutex = PTHREAD_MUTEX_INITIALIZER;
static profile_list_t live;
static profile_list_t candidate;
static bool loaded;
static bool write_blocked;
static char payload[BELL_PROFILE_JSON_MAX_BYTES + 1 + 5];
static bell_profile_schedule_count_t count_schedules;
static edit_observer_t edit_observer;
#ifdef CONFIG_SMARTBELL_PROFILE_SCHEDULING
static int32_t scheduled_profile_id;
static bool activation_storage_ready;
static bool explicit_schedule_scope;
static bool (*activation_references)(int32_t id);
#endif

bool bell_timetable_lock(void)
{
    return pthread_mutex_lock(&timetable_mutex) == 0;
}

void bell_timetable_unlock(void)
{
    pthread_mutex_unlock(&timetable_mutex);
}

static int find_profile(const profile_list_t *list, int32_t id)
{
    for (size_t i = 0; i < list->count; ++i) {
        if (list->items[i].id == id) {
            return (int)i;
        }
    }
    return -1;
}

int32_t bell_profiles_active_id_locked(void)
{
#ifdef CONFIG_SMARTBELL_PROFILE_SCHEDULING
    if (loaded && scheduled_profile_id > 0) {
        return scheduled_profile_id;
    }
#endif
    return loaded ? live.default_id : 0;
}

#ifdef CONFIG_SMARTBELL_PROFILE_SCHEDULING
const bell_profile_t *bell_profiles_find_locked(int32_t id)
{
    int index = loaded ? find_profile(&live, id) : -1;
    return index < 0 ? NULL : &live.items[index];
}

int32_t bell_profiles_default_id_locked(void)
{
    return loaded ? live.default_id : 0;
}

bool bell_profiles_uses_explicit_schedule_scope_locked(void)
{
    return explicit_schedule_scope;
}

void bell_profiles_register_activation_references_locked(bool (*contains)(int32_t id))
{
    activation_references = contains;
}

void bell_profiles_publish_selection_locked(int32_t scheduled_id, bool storage_ready, bool has_periods)
{
    scheduled_profile_id = scheduled_id;
    activation_storage_ready = storage_ready;
    explicit_schedule_scope = has_periods || !storage_ready;
}
#endif

bool bell_profiles_has_id_locked(int32_t id)
{
    return loaded && find_profile(&live, id) >= 0;
}

bool bell_profiles_storage_stable_locked(void)
{
    return loaded && !write_blocked;
}

void bell_profiles_register_schedule_counts_locked(bell_profile_schedule_count_t provider)
{
    count_schedules = provider;
}

esp_err_t bell_profiles_observe_edits(esp_err_t (*begin)(void), void (*end)(bell_profiles_change_t))
{
    if (begin == NULL || end == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!bell_timetable_lock()) {
        return ESP_FAIL;
    }
    esp_err_t error = ESP_ERR_INVALID_STATE;
    if (edit_observer.begin == NULL) {
        edit_observer = (edit_observer_t){.begin = begin, .end = end};
        error = ESP_OK;
    }
    bell_timetable_unlock();
    return error;
}

static bool present(const cJSON *field)
{
    return field != NULL && !cJSON_IsNull(field);
}

static const char *apply_fields(const cJSON *object, bell_profile_t *profile, bool adding)
{
    const cJSON *name, *description, *enabled;
    if (!cJSON_IsObject(object) ||
        !bell_json_find_field(object, "name", &name) ||
        !bell_json_find_field(object, "description", &description) ||
        !bell_json_find_field(object, "enabled", &enabled)) {
        return "Invalid JSON command";
    }
    if (adding && !cJSON_IsString(name)) {
        return "New profile requires name";
    }
    if (present(name)) {
        if (!cJSON_IsString(name)) {
            return "name must be text";
        }
        size_t length = strlen(name->valuestring);
        if (length == 0 || length > BELL_PROFILE_NAME_BYTES) {
            return "Profile name must be 1..24 bytes";
        }
        memcpy(profile->name, name->valuestring, length + 1);
    }
    if (present(description)) {
        if (!cJSON_IsString(description)) {
            return "description must be text";
        }
        size_t length = strlen(description->valuestring);
        if (length > BELL_PROFILE_DESCRIPTION_BYTES) {
            return "description must be at most 64 bytes";
        }
        memcpy(profile->description, description->valuestring, length + 1);
    }
    if (present(enabled)) {
        if (!cJSON_IsBool(enabled)) {
            return "enabled must be true or false";
        }
        profile->enabled = cJSON_IsTrue(enabled);
    }
    return NULL;
}

static cJSON *append_profile(cJSON *array, const bell_profile_t *profile)
{
    cJSON *item = cJSON_CreateObject();
    if (item == NULL || !cJSON_AddNumberToObject(item, "id", profile->id) ||
        !cJSON_AddStringToObject(item, "name", profile->name) ||
        !cJSON_AddStringToObject(item, "description", profile->description) ||
        !cJSON_AddBoolToObject(item, "enabled", profile->enabled) ||
        !cJSON_AddItemToArray(array, item)) {
        cJSON_Delete(item);
        return NULL;
    }
    return item;
}

cJSON *bell_profiles_list_to_json(const bell_profiles_snapshot_t *snapshot)
{
    cJSON *array = cJSON_CreateArray();
    if (array == NULL) {
        return NULL;
    }
    for (size_t i = 0; i < snapshot->count; ++i) {
        cJSON *item = append_profile(array, &snapshot->items[i]);
        if (item == NULL || !cJSON_AddNumberToObject(item, "schedule_count", snapshot->schedule_counts[i])) {
            cJSON_Delete(array);
            return NULL;
        }
    }
    return array;
}

static const char *save_candidate(void)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *array = NULL;
    if (root != NULL && cJSON_AddNumberToObject(root, "active_profile_id", candidate.default_id)) {
        array = cJSON_AddArrayToObject(root, "profiles");
    }
    bool complete = array != NULL;
    for (size_t i = 0; complete && i < candidate.count; ++i) {
        complete = append_profile(array, &candidate.items[i]) != NULL;
    }
    bool fits = complete && cJSON_PrintPreallocated(root, payload, sizeof(payload), false) &&
                strlen(payload) <= BELL_PROFILE_JSON_MAX_BYTES;
    cJSON_Delete(root);
    if (!complete) {
        return "Insufficient RAM serializing profiles";
    }
    if (!fits) {
        return "Profiles JSON exceeds 3000 bytes";
    }

    bell_storage_stage_t stage;
    esp_err_t error = bell_storage_write_string(storage_namespace, profile_key, payload, &stage);
    if (error == ESP_OK) {
        return NULL;
    }
    if (error == ESP_ERR_NVS_INVALID_STATE || stage == BELL_STORAGE_COMMIT ||
        (stage == BELL_STORAGE_WRITE && error != ESP_ERR_NVS_NOT_ENOUGH_SPACE &&
         error != ESP_ERR_NVS_VALUE_TOO_LONG)) {
        // The previous RAM snapshot is readable, but durable eligibility is now unknown.
        write_blocked = true;
    }
    return stage == BELL_STORAGE_OPEN ? "Cannot open flash for profiles" : save_error;
}

static const char *parse_candidate(const cJSON *root)
{
    const cJSON *active, *array;
    if (!cJSON_IsObject(root) || !bell_json_find_field(root, "active_profile_id", &active) ||
        !bell_json_find_field(root, "profiles", &array) || !bell_json_is_int(active) || !cJSON_IsArray(array)) {
        return "Invalid profiles object or active profile ID";
    }
    candidate.count = 0;
    candidate.default_id = active->valueint;
    const cJSON *item;
    cJSON_ArrayForEach(item, array) {
        if (candidate.count == BELL_MAX_PROFILES) {
            return "Maximum 8 profiles reached";
        }
        const cJSON *id;
        if (!cJSON_IsObject(item) || !bell_json_find_field(item, "id", &id) ||
            !bell_json_is_int(id) || id->valueint <= 0) {
            return "Profile id must be a positive integer";
        }
        if (find_profile(&candidate, id->valueint) >= 0) {
            return "Profile ID already exists";
        }
        bell_profile_t profile = {.id = id->valueint, .enabled = true};
        const char *error = apply_fields(item, &profile, true);
        if (error != NULL) {
            return error;
        }
        candidate.items[candidate.count++] = profile;
    }
    int index = find_profile(&candidate, candidate.default_id);
    if (index < 0 || !candidate.items[index].enabled || find_profile(&candidate, BELL_DEFAULT_PROFILE_ID) < 0) {
        return "Missing Default or missing/disabled active profile";
    }
    return NULL;
}

esp_err_t bell_profiles_load(void)
{
    if (!bell_timetable_lock()) {
        return ESP_FAIL;
    }
    if (write_blocked) {
        bell_timetable_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    loaded = false;
    bool exists;
    esp_err_t error = bell_storage_key_exists(storage_namespace, profile_key, &exists);
    if (error == ESP_OK && exists) {
        error = bell_storage_read_string(storage_namespace, profile_key, payload, BELL_PROFILE_JSON_MAX_BYTES + 1);
        if (error == ESP_ERR_NVS_NOT_FOUND) {
            // NVS can invalidate an indexed value after reading its payload CRC.
            write_blocked = true;
            error = ESP_ERR_INVALID_RESPONSE;
        }
    }
    if (error == ESP_OK && !exists) {
        candidate = (profile_list_t){.default_id = BELL_DEFAULT_PROFILE_ID, .count = 1,
                                     .items = {{.id = BELL_DEFAULT_PROFILE_ID, .name = "Default", .enabled = true}}};
        const char *reason = save_candidate();
        error = reason == NULL ? ESP_OK : ESP_FAIL;
        if (reason != NULL) {
            ESP_LOGE(TAG, "Default profile save failed: %s", reason);
        }
    } else if (error == ESP_OK) {
        cJSON *root = bell_json_parse(payload, strlen(payload));
        const char *reason = parse_candidate(root);
        cJSON_Delete(root);
        if (reason != NULL) {
            ESP_LOGE(TAG, "Invalid stored profiles: %s", reason);
            error = ESP_ERR_INVALID_RESPONSE;
        }
    }
    if (error == ESP_OK) {
        live = candidate;
        loaded = true;
        ESP_LOGI(TAG, "Loaded %u profiles, saved profile %" PRId32, (unsigned)live.count, live.default_id);
    } else {
        ESP_LOGE(TAG, "Profile load failed: %s", esp_err_to_name(error));
    }
    bell_timetable_unlock();
    return error;
}

static bell_profiles_result_t stage_change(profile_operation_t operation, int32_t id, const cJSON *fields,
                                           bool *changed)
{
    int index = find_profile(&live, id);
    candidate = live;
    *changed = true;
    if (operation == PROFILE_ADD) {
        if (index >= 0) {
            return (bell_profiles_result_t){.error = "Profile ID already exists", .include_id = true};
        }
        if (live.count == BELL_MAX_PROFILES) {
            return (bell_profiles_result_t){.error = "Maximum 8 profiles reached"};
        }
        bell_profile_t profile = {.id = id, .enabled = true};
        const char *error = apply_fields(fields, &profile, true);
        if (error != NULL) {
            return (bell_profiles_result_t){.error = error, .include_id = true};
        }
        candidate.items[candidate.count++] = profile;
        return (bell_profiles_result_t){0};
    }
    if (index < 0) {
        return (bell_profiles_result_t){.error = "Profile not found", .include_id = true};
    }

    bell_profile_t *profile = &candidate.items[index];
    if (operation == PROFILE_UPDATE) {
        const char *error = apply_fields(fields, profile, false);
        if (error == NULL && id == bell_profiles_active_id_locked() && !profile->enabled) {
            error = "Cannot disable the active profile";
        } else if (error == NULL && id == live.default_id && !profile->enabled) {
            error = "Cannot disable the default profile";
        }
        if (error != NULL) {
            return (bell_profiles_result_t){.error = error, .include_id = true};
        }
        const bell_profile_t *original = &live.items[index];
        *changed = profile->enabled != original->enabled || strcmp(profile->name, original->name) != 0 ||
                   strcmp(profile->description, original->description) != 0;
    } else if (operation == PROFILE_ACTIVATE || operation == PROFILE_SET_DEFAULT) {
#ifdef CONFIG_SMARTBELL_PROFILE_SCHEDULING
        if (operation == PROFILE_ACTIVATE && scheduled_profile_id > 0) {
            return (bell_profiles_result_t){.error = "A profile activation is active; use SET_DEFAULT_PROFILE",
                                           .include_id = true};
        }
        if (operation == PROFILE_ACTIVATE && activation_references != NULL && !activation_storage_ready) {
            return (bell_profiles_result_t){.error = "Profile activation storage unavailable", .include_id = true};
        }
#endif
        if (!profile->enabled) {
            return (bell_profiles_result_t){.error = "Disabled profile cannot be activated", .include_id = true};
        }
        candidate.default_id = id;
        *changed = id != live.default_id;
    } else {
        if (id == BELL_DEFAULT_PROFILE_ID) {
            return (bell_profiles_result_t){.error = "Default profile cannot be deleted", .include_id = true};
        }
#ifdef CONFIG_SMARTBELL_PROFILE_SCHEDULING
        if (activation_references != NULL && !activation_storage_ready) {
            return (bell_profiles_result_t){.error = "Unable to verify profile activation references", .include_id = true};
        }
        if (activation_references != NULL && activation_references(id)) {
            return (bell_profiles_result_t){.error = "Profile is referenced by an activation period",
                                           .include_id = true};
        }
#endif
        if (id == live.default_id) {
            return (bell_profiles_result_t){.error = "Switch to another profile first", .include_id = true};
        }
        size_t count;
        if (count_schedules == NULL || count_schedules(id, &count) != ESP_OK) {
            return (bell_profiles_result_t){.error = "Unable to verify profile schedules", .include_id = true};
        }
        if (count != 0) {
            return (bell_profiles_result_t){.error = "Profile has schedules; move/delete them before deleting profile",
                                           .include_id = true};
        }
        --candidate.count;
        memmove(profile, profile + 1, (candidate.count - (size_t)index) * sizeof(*profile));
    }
    return (bell_profiles_result_t){0};
}

static bell_profiles_result_t modify(profile_operation_t operation, int32_t id, const cJSON *fields)
{
    if (id <= 0) {
        return (bell_profiles_result_t){.error = "A positive profile id is required"};
    }
    bell_profiles_result_t result = {.error = unavailable, .include_id = true};
    if (!bell_timetable_lock()) {
        return result;
    }
    edit_observer_t observer = edit_observer;
    bell_timetable_unlock();
    if (observer.begin != NULL && observer.begin() != ESP_OK) {
        return (bell_profiles_result_t){.error = "Scheduler unavailable", .include_id = true};
    }

    bell_profiles_change_t event = BELL_PROFILES_UNCHANGED;
    int32_t committed_active = 0;
    const char *failed_save = NULL;
    if (bell_timetable_lock()) {
        if (loaded && write_blocked) {
            result = (bell_profiles_result_t){.error = save_error, .include_id = true, .save_failed = true};
        } else if (loaded) {
            bool changed;
            result = stage_change(operation, id, fields, &changed);
            if (result.error == NULL && changed) {
                const char *reason = save_candidate();
                if (reason == NULL) {
                    int32_t prior_active = bell_profiles_active_id_locked();
#ifdef CONFIG_SMARTBELL_PROFILE_SCHEDULING
                    int index = operation == PROFILE_UPDATE ? find_profile(&live, id) : -1;
                    if (candidate.default_id != live.default_id ||
                        (index >= 0 && candidate.items[index].enabled != live.items[index].enabled)) {
                        event = BELL_PROFILES_SELECTION_CHANGED;
                    }
#endif
                    live = candidate;
                    committed_active = bell_profiles_active_id_locked();
                    if (committed_active != prior_active) {
                        event = BELL_PROFILES_ACTIVE_CHANGED;
                    }
                } else {
                    event = write_blocked ? BELL_PROFILES_STORAGE_UNCERTAIN : BELL_PROFILES_UNCHANGED;
                    result = (bell_profiles_result_t){.error = reason, .include_id = true, .save_failed = true};
                    failed_save = reason;
                }
            }
        }
        bell_timetable_unlock();
    }
    if (observer.end != NULL) {
        observer.end(event);
    }
    if (committed_active > 0) {
        static const char *const actions[] = {"created", "updated", "deleted", "activated", "saved as default"};
        ESP_LOGI(TAG, "Profile %" PRId32 " %s and committed, active profile %" PRId32,
                 id, actions[operation], committed_active);
    } else if (failed_save != NULL) {
        ESP_LOGE(TAG, "Profile save failed: %s", failed_save);
    } else if (result.error != NULL && !result.save_failed) {
        ESP_LOGW(TAG, "Profile %" PRId32 ": %s", id, result.error);
    }
    return result;
}

bell_profiles_result_t bell_profiles_add(int32_t id, const cJSON *fields)
{
    return modify(PROFILE_ADD, id, fields);
}

bell_profiles_result_t bell_profiles_update(int32_t id, const cJSON *fields)
{
    return modify(PROFILE_UPDATE, id, fields);
}

bell_profiles_result_t bell_profiles_delete(int32_t id)
{
    return modify(PROFILE_DELETE, id, NULL);
}

bell_profiles_result_t bell_profiles_set_active(int32_t id)
{
    return modify(PROFILE_ACTIVATE, id, NULL);
}

#ifdef CONFIG_SMARTBELL_PROFILE_SCHEDULING
bell_profiles_result_t bell_profiles_set_default(int32_t id)
{
    return modify(PROFILE_SET_DEFAULT, id, NULL);
}
#endif

static esp_err_t copy_profile(int32_t id, bell_profile_t *profile)
{
    if (profile == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!bell_timetable_lock()) {
        return ESP_FAIL;
    }
    esp_err_t error = ESP_ERR_INVALID_STATE;
    if (loaded) {
        int index = find_profile(&live, id == 0 ? bell_profiles_active_id_locked() : id);
        error = index >= 0 ? ESP_OK : ESP_ERR_NOT_FOUND;
        if (index >= 0) {
            *profile = live.items[index];
        }
    }
    bell_timetable_unlock();
    return error;
}

esp_err_t bell_profiles_get(int32_t id, bell_profile_t *profile)
{
    return id > 0 ? copy_profile(id, profile) : ESP_ERR_INVALID_ARG;
}

esp_err_t bell_profiles_get_active(bell_profile_t *profile)
{
    return copy_profile(0, profile);
}

esp_err_t bell_profiles_get_all(bell_profiles_snapshot_t *snapshot)
{
    if (snapshot == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!bell_timetable_lock()) {
        return ESP_FAIL;
    }
    esp_err_t error = loaded ? ESP_ERR_INVALID_STATE : ESP_ERR_NOT_FOUND;
    if (loaded && count_schedules != NULL) {
        error = ESP_OK;
        for (size_t i = 0; i < live.count && error == ESP_OK; ++i) {
            error = count_schedules(live.items[i].id, &snapshot->schedule_counts[i]);
        }
        if (error == ESP_OK) {
            snapshot->active_id = bell_profiles_active_id_locked();
            snapshot->count = live.count;
            memcpy(snapshot->items, live.items, live.count * sizeof(live.items[0]));
        }
    }
    bell_timetable_unlock();
    return error;
}

bool bell_profiles_is_active_and_enabled(int32_t id)
{
    if (id <= 0 || !bell_timetable_lock()) {
        return false;
    }
    bool active = false;
    if (bell_profiles_storage_stable_locked() && id == bell_profiles_active_id_locked()) {
        int index = find_profile(&live, id);
        active = index >= 0 && live.items[index].enabled;
    }
    bell_timetable_unlock();
    return active;
}
