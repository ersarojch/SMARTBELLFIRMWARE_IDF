#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "bell_config.h"
#include "cJSON.h"
#include "esp_err.h"

typedef enum {
    BELL_HOLIDAY,
    BELL_VACATION,
} bell_holiday_type_t;

typedef struct {
    int32_t id;
    char name[BELL_HOLIDAY_NAME_BYTES + 1];
    bell_holiday_type_t type;
    uint32_t dates[BELL_MAX_HOLIDAY_DATES]; // Local YYYYMMDD keys.
    uint8_t date_count;
    uint32_t start_date;
    uint32_t end_date;
    bool enabled;
} bell_holiday_t;

typedef struct {
    size_t count;
    bell_holiday_t items[BELL_MAX_HOLIDAYS];
} bell_holidays_snapshot_t;

typedef struct {
    const char *error; // NULL on success. Error strings have static storage.
    bool include_id;
    bool save_failed;
} bell_holidays_result_t;

typedef enum {
    BELL_HOLIDAYS_ALLOWED,
    BELL_HOLIDAYS_BLOCKED_HOLIDAY,
    BELL_HOLIDAYS_BLOCKED_VACATION,
    BELL_HOLIDAYS_UNAVAILABLE,
} bell_holidays_eligibility_t;

/** Load during startup after NVS init and before starting the scheduler. */
esp_err_t bell_holidays_load(void);
bool bell_holidays_ready(void);
bell_holidays_eligibility_t bell_holidays_check_date(uint32_t date_key);

/** Add and update read an object decoded by bell_json_parse(). Update accepts enabled. */
bell_holidays_result_t bell_holidays_add(int32_t id, const cJSON *fields);
bell_holidays_result_t bell_holidays_update(int32_t id, const cJSON *fields);
bell_holidays_result_t bell_holidays_delete(int32_t id);
bell_holidays_result_t bell_holidays_clear(void);
esp_err_t bell_holidays_get(int32_t id, bell_holiday_t *holiday);
esp_err_t bell_holidays_get_all(bell_holidays_snapshot_t *snapshot);

/** Build the V1.8 list array. The caller owns it. */
cJSON *bell_holidays_list_to_json(const bell_holidays_snapshot_t *snapshot);

/** Register once before the scheduler starts. Hooks run outside the timetable lock.
 * End receives true after a successful edit or an uncertain storage outcome.
 */
esp_err_t bell_holidays_observe_edits(esp_err_t (*begin)(void), void (*end)(bool rules_changed));
