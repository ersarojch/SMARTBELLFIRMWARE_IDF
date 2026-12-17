#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "bell_config.h"
#include "cJSON.h"
#include "esp_err.h"

typedef struct {
    int32_t id;
    char name[BELL_PROFILE_NAME_BYTES + 1];
    char description[BELL_PROFILE_DESCRIPTION_BYTES + 1];
    bool enabled;
} bell_profile_t;

typedef struct {
    int32_t active_id;
    size_t count;
    bell_profile_t items[BELL_MAX_PROFILES];
    size_t schedule_counts[BELL_MAX_PROFILES];
} bell_profiles_snapshot_t;

typedef struct {
    const char *error; // NULL on success. Error strings have static storage.
    bool include_id;
    bool save_failed;
} bell_profiles_result_t;

/** Load once at startup after NVS init and before loading schedules or starting workers. */
esp_err_t bell_profiles_load(void);

/** Add and update take an object decoded by bell_json_parse(). Update accepts enabled. */
bell_profiles_result_t bell_profiles_add(int32_t id, const cJSON *fields);
bell_profiles_result_t bell_profiles_update(int32_t id, const cJSON *fields);
bell_profiles_result_t bell_profiles_delete(int32_t id);
bell_profiles_result_t bell_profiles_set_active(int32_t id);
#ifdef CONFIG_SMARTBELL_PROFILE_SCHEDULING
bell_profiles_result_t bell_profiles_set_default(int32_t id);
#endif

esp_err_t bell_profiles_get_active(bell_profile_t *profile);
esp_err_t bell_profiles_get(int32_t id, bell_profile_t *profile);
esp_err_t bell_profiles_get_all(bell_profiles_snapshot_t *snapshot);
bool bell_profiles_is_active_and_enabled(int32_t id);

/** Build the V1.8 profile array with schedule counts. The caller owns it. */
cJSON *bell_profiles_list_to_json(const bell_profiles_snapshot_t *snapshot);
