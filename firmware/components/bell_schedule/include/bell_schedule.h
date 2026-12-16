#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "bell_config.h"
#include "cJSON.h"
#include "esp_err.h"

typedef enum {
    BELL_SCHEDULE_WEEKLY,
    BELL_SCHEDULE_DATES,
} bell_schedule_type_t;

typedef struct {
    int32_t id;
    int32_t profile_id;
    char name[BELL_SCHEDULE_NAME_BYTES + 1];
    bell_schedule_type_t type;
    uint8_t hour;
    uint8_t minute;
    uint32_t duration_ms;
    uint8_t days_mask; // Sunday is bit 0.
    uint8_t date_count;
    uint32_t dates[BELL_MAX_SCHEDULE_DATES]; // YYYYMMDD
    bool enabled;
} bell_schedule_t;

typedef struct {
    int32_t active_profile_id;
    int32_t profile_id;
    size_t count;
    bell_schedule_t items[BELL_MAX_SCHEDULES];
} bell_schedule_snapshot_t;

typedef struct {
    const char *error; // NULL on success; otherwise a static diagnostic string.
    bool include_id;
    bool save_failed;
} bell_schedule_result_t;

/** Load the schedule list from initialized storage after bell_profiles_load(). */
esp_err_t bell_schedule_load(void);

/** Mutations receive a positive schedule ID and an object decoded by bell_json_parse(). */
bell_schedule_result_t bell_schedule_add(int32_t id, const cJSON *fields);
/** Apply partial fields, including enabled, and commit before publishing the update. */
bell_schedule_result_t bell_schedule_update(int32_t id, const cJSON *fields);
bell_schedule_result_t bell_schedule_delete(int32_t id);
bell_schedule_result_t bell_schedule_clear(void);

esp_err_t bell_schedule_get(int32_t id, bell_schedule_t *schedule);
/** Copy a consistent snapshot. A NULL profile_id selects the active profile. */
bell_schedule_result_t bell_schedule_get_all(bool all, const int32_t *profile_id, bell_schedule_snapshot_t *snapshot);
esp_err_t bell_schedule_count(size_t *count);

/** Build a V1.8 record array from validated schedule entries. The caller owns it. */
cJSON *bell_schedule_list_to_json(const bell_schedule_t *items, size_t count);
