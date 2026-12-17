#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "rtc_driver.h"
#include "sdkconfig.h"

// These interfaces are available in the automatic scheduler bench build.
esp_err_t bell_scheduler_init(void);
esp_err_t bell_scheduler_start(void);
esp_err_t bell_scheduler_stop(void);
bool bell_scheduler_is_running(void);

esp_err_t bell_scheduler_start_manual(uint32_t duration_ms);
esp_err_t bell_scheduler_stop_all(void);
esp_err_t bell_scheduler_set_time(const rtc_datetime_t *time);

typedef enum {
    BELL_SCHEDULE_EDIT_FAILED,
    BELL_SCHEDULE_EDIT_SAVED,
    BELL_SCHEDULE_EDIT_DELETED,
    BELL_SCHEDULE_EDIT_CLEARED,
    BELL_SCHEDULER_TIMETABLE_CHANGED,
    BELL_SCHEDULER_PROFILE_PERIOD_EDIT,
    BELL_SCHEDULER_PROFILE_REFRESH,
} bell_scheduler_edit_t;

/** The serialized command writer brackets a schedule mutation with these calls.
 * End a successful begin even when the mutation fails. Supply the affected ID for saved and deleted records.
 */
esp_err_t bell_scheduler_begin_edit(void);
void bell_scheduler_end_edit(bell_scheduler_edit_t edit, int32_t id);

#ifdef CONFIG_SMARTBELL_PROFILE_SCHEDULING
esp_err_t bell_scheduler_refresh_profile(void);
#endif
