#pragma once

#include "bell_profiles.h"
#include "rtc_driver.h"

enum { BELL_PROFILE_SCHEDULE_PAGE_SIZE = 16, BELL_PROFILE_SCHEDULE_TIME_CAPACITY = 9 };

typedef struct {
    uint32_t date; // YYYYMMDD
    uint32_t second; // Seconds since local midnight.
} bell_profile_schedule_time_t;

typedef struct {
    int32_t id;
    int32_t profile_id;
    bell_profile_schedule_time_t start;
    bell_profile_schedule_time_t end;
    bool enabled;
} bell_profile_schedule_t;

enum {
    BELL_PROFILE_SCHEDULE_PROFILE = 1 << 0,
    BELL_PROFILE_SCHEDULE_START_DATE = 1 << 1,
    BELL_PROFILE_SCHEDULE_START_TIME = 1 << 2,
    BELL_PROFILE_SCHEDULE_END_DATE = 1 << 3,
    BELL_PROFILE_SCHEDULE_END_TIME = 1 << 4,
    BELL_PROFILE_SCHEDULE_ENABLED = 1 << 5,
    BELL_PROFILE_SCHEDULE_REQUIRED = BELL_PROFILE_SCHEDULE_ENABLED - 1,
};

typedef struct {
    unsigned fields;
    bell_profile_schedule_t period;
} bell_profile_schedule_patch_t;

typedef enum {
    BELL_PROFILE_SCHEDULE_ADD,
    BELL_PROFILE_SCHEDULE_UPDATE,
    BELL_PROFILE_SCHEDULE_ENABLE,
    BELL_PROFILE_SCHEDULE_DELETE,
} bell_profile_schedule_edit_t;

typedef struct {
    const char *error;
    int32_t id;
    bool reevaluate;
} bell_profile_schedule_result_t;

typedef struct {
    rtc_datetime_t now;
    bool rtc_valid;
    int32_t default_id;
    int32_t effective_id;
    char default_name[BELL_PROFILE_NAME_BYTES + 1];
    char effective_name[BELL_PROFILE_NAME_BYTES + 1];
    bell_profile_schedule_t current;
    bell_profile_schedule_t next;
    size_t total;
    size_t enabled;
} bell_profile_scheduler_status_t;

/** Load after profiles. Period edits and samples share the timetable lock. */
esp_err_t bell_profile_scheduler_load(void);
/** Apply an authoritative RTC sample or NULL for invalid time. False inhibits automatic bells. */
bool bell_profile_scheduler_sample(const rtc_datetime_t *time);
/** Bracket this durable edit with the bell scheduler's existing edit API. */
bell_profile_schedule_result_t bell_profile_scheduler_edit(bell_profile_schedule_edit_t edit, int32_t id,
                                                           const bell_profile_schedule_patch_t *patch);
esp_err_t bell_profile_scheduler_default(bell_profile_t *profile);
esp_err_t bell_profile_scheduler_status(bell_profile_scheduler_status_t *status);
esp_err_t bell_profile_scheduler_get(int32_t id, bell_profile_schedule_t *period);
esp_err_t bell_profile_scheduler_list(int32_t after_id, bell_profile_schedule_t *items, size_t limit,
                                     size_t *count, size_t *total, int32_t *next_after_id);
