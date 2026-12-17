#include "sdkconfig.h"

#ifdef CONFIG_SMARTBELL_SCHEDULER_ENABLED

#include "bell_scheduler.h"

#include <inttypes.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "bell_config.h"
#include "bell_holidays.h"
#include "bell_output.h"
#include "bell_profile_scheduler.h"
#include "bell_profiles_integration.h"
#include "bell_schedule.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

typedef struct {
    int32_t id;
    uint32_t queued_through;
    uint32_t skip_minute;
    bool pending;
} occurrence_t;

static const char *const TAG = "SCHEDULER";
static pthread_mutex_t scheduler_mutex = PTHREAD_MUTEX_INITIALIZER;
static StaticTask_t worker_buffer;
static StackType_t worker_stack[BELL_SCHEDULER_STACK_BYTES / sizeof(StackType_t)];
static TaskHandle_t worker;
static bool initialized;
static bool running;

// The command owner brackets schedule publications and RTC writes. A completed RTC
// read is discarded if a command or lifecycle change overlapped it.
static unsigned changes_in_progress;
static uint32_t revision;
static int64_t next_rtc_poll_us;
static bool clock_usable;
static uint32_t clock_second;
static int64_t clock_sample_us;
static esp_err_t rtc_error;
static bool profile_available;
static bell_holidays_eligibility_t last_holiday_status = BELL_HOLIDAYS_ALLOWED;

static bell_schedule_snapshot_t snapshot;
static occurrence_t occurrences[BELL_MAX_SCHEDULES];
static uint32_t skip_minute_all;
static bool output_active;
static bool automatic_ring;
static int64_t gap_until_us;

_Static_assert(BELL_SCHEDULER_STACK_BYTES % sizeof(StackType_t) == 0, "Scheduler stack alignment");
_Static_assert(pdMS_TO_TICKS(BELL_SCHEDULER_TICK_MS) > 0, "Scheduler period must be at least one tick");

static bool lock_scheduler(void)
{
    if (pthread_mutex_lock(&scheduler_mutex) != 0) {
        ESP_LOGE(TAG, "Scheduler lock failed");
        return false;
    }
    return true;
}

static uint32_t date_key(const rtc_datetime_t *time)
{
    return (uint32_t)time->year * 10000U + time->month * 100U + time->day;
}

static uint32_t wall_seconds(const rtc_datetime_t *time)
{
    // rtc_driver validates Gregorian dates in the 2000–2099 range.
    static const uint16_t month_offsets[] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};
    unsigned years = time->year - 2000U;
    uint32_t days = years * 365U + (years + 3U) / 4U + month_offsets[time->month - 1] + time->day - 1U;
    if (years % 4U == 0 && time->month > 2) {
        ++days;
    }
    return days * 86400U + time->hour * 3600U + time->minute * 60U + time->second;
}

static uint32_t minute_key(uint32_t seconds)
{
    return seconds / 60U + 1U; // Zero means no occurrence.
}

static bool is_eligible(const bell_schedule_t *schedule)
{
    // refresh_snapshot validates the active ID against the profile model.
    return schedule->enabled && schedule->profile_id == snapshot.active_profile_id;
}

static bool matches_minute(const bell_schedule_t *schedule, const rtc_datetime_t *time)
{
    if (!is_eligible(schedule) || schedule->hour != time->hour || schedule->minute != time->minute) {
        return false;
    }
    if (schedule->type == BELL_SCHEDULE_WEEKLY) {
        return (schedule->days_mask & (1U << time->day_of_week)) != 0;
    }
    uint32_t today = date_key(time);
    for (uint8_t i = 0; i < schedule->date_count; ++i) {
        if (schedule->dates[i] == today) {
            return true;
        }
    }
    return false;
}

static occurrence_t *find_occurrence(int32_t id, bool create)
{
    occurrence_t *free_slot = NULL;
    for (size_t i = 0; i < BELL_MAX_SCHEDULES; ++i) {
        occurrence_t *entry = &occurrences[i];
        if (entry->id == id) {
            return entry;
        }
        if (entry->id == 0 && free_slot == NULL) {
            free_slot = entry;
        }
    }
    if (create && free_slot != NULL) {
        *free_slot = (occurrence_t){.id = id};
        return free_slot;
    }
    return NULL;
}

static void discard_pending(void)
{
    for (size_t i = 0; i < BELL_MAX_SCHEDULES; ++i) {
        occurrences[i].pending = false;
    }
}

static void invalidate_clock(void)
{
    clock_usable = false;
    discard_pending();
}

static void observe_output(void)
{
    bool is_active = bell_output_is_ringing();
    if (output_active && !is_active) {
        gap_until_us = esp_timer_get_time() + BELL_SCHEDULER_GAP_MS * 1000;
        automatic_ring = false;
    }
    output_active = is_active;
}

static esp_err_t stop_output(void)
{
    esp_err_t error = bell_output_stop();
    if (error == ESP_OK) {
        output_active = false;
        automatic_ring = false;
        gap_until_us = esp_timer_get_time() + BELL_SCHEDULER_GAP_MS * 1000;
    } else {
        ESP_LOGE(TAG, "Bell stop failed: %s", esp_err_to_name(error));
    }
    return error;
}

static esp_err_t stop_automatic_output(void)
{
    observe_output();
    return automatic_ring ? stop_output() : ESP_OK;
}

static bool refresh_snapshot(void)
{
    bell_schedule_result_t result = bell_schedule_get_all(true, NULL, &snapshot);
    bool available = result.error == NULL && bell_profiles_is_active_and_enabled(snapshot.active_profile_id);
    if (available != profile_available) {
        if (available) {
            ESP_LOGI(TAG, "Active profile %" PRId32, snapshot.active_profile_id);
        } else {
            ESP_LOGW(TAG, "Active profile unavailable");
        }
        profile_available = available;
    }
    return available;
}

static void report_rtc_result(esp_err_t error)
{
    if (error == rtc_error) {
        return;
    }
    if (error == ESP_OK) {
        ESP_LOGI(TAG, "RTC valid again");
    } else if (error == ESP_ERR_INVALID_RESPONSE) {
        ESP_LOGW(TAG, "Invalid RTC time");
    } else {
        ESP_LOGW(TAG, "RTC unavailable: %s", esp_err_to_name(error));
    }
    rtc_error = error;
}

static void report_holiday_status(bell_holidays_eligibility_t status)
{
    if (status == last_holiday_status) {
        return;
    }
    switch (status) {
    case BELL_HOLIDAYS_ALLOWED:
        ESP_LOGI(TAG, "Holiday and vacation restrictions clear for the current date");
        break;
    case BELL_HOLIDAYS_BLOCKED_HOLIDAY:
        ESP_LOGI(TAG, "Automatic ringing suppressed by holiday");
        break;
    case BELL_HOLIDAYS_BLOCKED_VACATION:
        ESP_LOGI(TAG, "Automatic ringing suppressed by vacation");
        break;
    case BELL_HOLIDAYS_UNAVAILABLE:
        ESP_LOGE(TAG, "Holiday configuration unavailable");
        break;
    }
    last_holiday_status = status;
}

static void accept_rtc_sample(const rtc_datetime_t *time, int64_t sample_us, bool date_allowed)
{
    uint32_t seconds = wall_seconds(time);
    uint32_t minute = minute_key(seconds);
    int64_t rtc_delta_us = ((int64_t)seconds - clock_second) * 1000000;
    bool jumped = clock_usable &&
                  (rtc_delta_us < 0 || llabs(rtc_delta_us - (sample_us - clock_sample_us)) >
                                      BELL_SCHEDULER_CLOCK_TOLERANCE_MS * 1000);
    if (jumped) {
        ESP_LOGW(TAG, "RTC clock jump detected; pending rings cleared");
    }
    if (!clock_usable || jumped) {
        discard_pending();
        skip_minute_all = minute;
    }
    clock_usable = true;
    clock_second = seconds;
    clock_sample_us = sample_us;

    if (!date_allowed) {
        discard_pending();
        return;
    }
    if (minute == skip_minute_all) {
        return;
    }
    for (size_t i = 0; i < snapshot.count; ++i) {
        const bell_schedule_t *schedule = &snapshot.items[i];
        if (!matches_minute(schedule, time)) {
            continue;
        }
        occurrence_t *entry = find_occurrence(schedule->id, true);
        if (entry == NULL) {
            ESP_LOGE(TAG, "No occurrence slot for schedule %" PRId32, schedule->id);
        } else if (minute > entry->queued_through && minute != entry->skip_minute) {
            entry->queued_through = minute;
            entry->pending = true;
            ESP_LOGI(TAG, "Schedule matched: ID=%" PRId32 " at %02u:%02u", schedule->id, time->hour, time->minute);
        }
    }
}

static void dispatch_pending(uint32_t date)
{
    if (!clock_usable || !profile_available || output_active || esp_timer_get_time() < gap_until_us) {
        return;
    }
    for (size_t i = 0; i < snapshot.count; ++i) {
        const bell_schedule_t *schedule = &snapshot.items[i];
        occurrence_t *entry = find_occurrence(schedule->id, false);
        if (entry == NULL || !entry->pending) {
            continue;
        }
        entry->pending = false;
        if (!is_eligible(schedule) || !bell_profiles_is_active_and_enabled(schedule->profile_id)) {
            continue;
        }
        bell_holidays_eligibility_t status = bell_holidays_check_date(date);
        if (status != BELL_HOLIDAYS_ALLOWED) {
            report_holiday_status(status);
            discard_pending();
            return;
        }
        esp_err_t error = bell_output_start(schedule->duration_ms);
        if (error == ESP_OK) {
            output_active = true;
            automatic_ring = true;
            ESP_LOGI(TAG, "Automatic bell triggered: ID=%" PRId32, schedule->id);
        } else {
            ESP_LOGE(TAG, "Bell trigger failed for ID=%" PRId32 ": %s", schedule->id, esp_err_to_name(error));
        }
        return;
    }
}

static void service_scheduler(void)
{
    if (!lock_scheduler()) {
        return;
    }
    if (!running || changes_in_progress > 0) {
        pthread_mutex_unlock(&scheduler_mutex);
        return;
    }
    observe_output();
    int64_t now_us = esp_timer_get_time();
    if (now_us < next_rtc_poll_us) {
        // Dequeue on a validated RTC sample below. The intervening ticks observe output completion.
        pthread_mutex_unlock(&scheduler_mutex);
        return;
    }
    uint32_t requested_revision = revision;
    const int64_t interval_us = BELL_SCHEDULER_RTC_POLL_MS * 1000;
    next_rtc_poll_us = now_us - next_rtc_poll_us >= interval_us ? now_us + interval_us :
                       next_rtc_poll_us + interval_us;
    pthread_mutex_unlock(&scheduler_mutex);

    rtc_datetime_t time;
    esp_err_t error = rtc_driver_get_time(&time);
    int64_t sample_us = esp_timer_get_time();

    if (!lock_scheduler()) {
        return;
    }
    if (running && changes_in_progress == 0 && requested_revision == revision) {
        report_rtc_result(error);
        bool profile_ready = true;
#ifdef CONFIG_SMARTBELL_PROFILE_SCHEDULING
        int32_t previous_profile = snapshot.active_profile_id;
        profile_ready = bell_profile_scheduler_sample(error == ESP_OK ? &time : NULL);
#endif
        if (error == ESP_OK && profile_ready && refresh_snapshot()) {
#ifdef CONFIG_SMARTBELL_PROFILE_SCHEDULING
            if (previous_profile != snapshot.active_profile_id) {
                discard_pending();
                stop_automatic_output();
                uint32_t minute = minute_key(wall_seconds(&time));
                if (time.second != 0 || minute <= minute_key(clock_second)) {
                    skip_minute_all = minute;
                }
            }
#endif
            uint32_t date = date_key(&time);
            bell_holidays_eligibility_t status = bell_holidays_check_date(date);
            report_holiday_status(status);
            accept_rtc_sample(&time, sample_us, status == BELL_HOLIDAYS_ALLOWED);
            observe_output();
            if (status == BELL_HOLIDAYS_ALLOWED) {
                dispatch_pending(date);
            } else if (status == BELL_HOLIDAYS_UNAVAILABLE && automatic_ring) {
                stop_automatic_output();
            }
        } else {
            invalidate_clock();
        }
    }
    pthread_mutex_unlock(&scheduler_mutex);
}

static void scheduler_task(void *arg)
{
    (void)arg;
#ifdef CONFIG_SMARTBELL_TASK_STACK_DIAGNOSTICS
    int64_t next_stack_report_us = 0;
#endif
    TickType_t wake = xTaskGetTickCount();
    for (;;) {
        if (!bell_scheduler_is_running()) {
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            wake = xTaskGetTickCount();
            continue;
        }
        service_scheduler();
#ifdef CONFIG_SMARTBELL_TASK_STACK_DIAGNOSTICS
        int64_t now_us = esp_timer_get_time();
        if (now_us >= next_stack_report_us) {
            ESP_LOGI(TAG, "Task minimum free stack: %u bytes", (unsigned)uxTaskGetStackHighWaterMark(NULL));
            next_stack_report_us = now_us + (int64_t)BELL_SCHEDULER_STACK_REPORT_MS * 1000;
        }
#endif
        if (xTaskDelayUntil(&wake, pdMS_TO_TICKS(BELL_SCHEDULER_TICK_MS)) == pdFALSE) {
            // Rebase after an overrun so repeated late samples cannot spin.
            vTaskDelay(1);
            wake = xTaskGetTickCount();
        }
    }
}

static void profile_edit_finished(bell_profiles_change_t change)
{
    if (change == BELL_PROFILES_SELECTION_CHANGED) {
        bell_scheduler_end_edit(BELL_SCHEDULER_PROFILE_PERIOD_EDIT, 0);
        return;
    }
    bell_scheduler_end_edit(change == BELL_PROFILES_UNCHANGED ? BELL_SCHEDULE_EDIT_FAILED :
                            BELL_SCHEDULER_TIMETABLE_CHANGED, 0);
}

static void holiday_edit_finished(bool rules_changed)
{
    bell_scheduler_end_edit(rules_changed ? BELL_SCHEDULER_TIMETABLE_CHANGED : BELL_SCHEDULE_EDIT_FAILED, 0);
}

esp_err_t bell_scheduler_init(void)
{
    if (!lock_scheduler()) {
        return ESP_FAIL;
    }
    esp_err_t error = ESP_OK;
    if (!initialized) {
        if (!bell_holidays_ready()) {
            ESP_LOGE(TAG, "Bench scheduler blocked: holiday configuration unavailable");
            error = ESP_ERR_INVALID_STATE;
        } else if (!refresh_snapshot()) {
            ESP_LOGW(TAG, "Bench scheduler blocked: active profile or schedule list unavailable");
            error = ESP_ERR_INVALID_STATE;
        } else {
            error = bell_holidays_observe_edits(bell_scheduler_begin_edit, holiday_edit_finished);
            if (error == ESP_OK) {
                error = bell_profiles_observe_edits(bell_scheduler_begin_edit, profile_edit_finished);
            }
            if (error == ESP_OK) {
                initialized = true;
                ESP_LOGI(TAG, "Initialized in automatic scheduler bench mode");
            }
        }
    }
    pthread_mutex_unlock(&scheduler_mutex);
    return error;
}

esp_err_t bell_scheduler_start(void)
{
    if (!lock_scheduler()) {
        return ESP_FAIL;
    }
    esp_err_t error = ESP_OK;
    if (!initialized || changes_in_progress > 0) {
        error = ESP_ERR_INVALID_STATE;
    } else if (!running) {
        if (worker == NULL) {
            worker = xTaskCreateStatic(scheduler_task, "bell_scheduler", BELL_SCHEDULER_STACK_BYTES, NULL,
                                       BELL_SCHEDULER_PRIORITY, worker_stack, &worker_buffer);
        }
        if (worker == NULL) {
            error = ESP_ERR_NO_MEM;
        } else {
            invalidate_clock();
            ++revision;
            next_rtc_poll_us = 0;
            running = true;
            xTaskNotifyGive(worker);
            ESP_LOGI(TAG, "Started: RTC poll %d ms, output gap at least %d ms",
                     BELL_SCHEDULER_RTC_POLL_MS, BELL_SCHEDULER_GAP_MS);
        }
    }
    pthread_mutex_unlock(&scheduler_mutex);
    return error;
}

esp_err_t bell_scheduler_stop(void)
{
    if (!lock_scheduler()) {
        return ESP_FAIL;
    }
    running = false;
    ++revision;
    invalidate_clock();
    esp_err_t error = stop_automatic_output();
    pthread_mutex_unlock(&scheduler_mutex);
    return error;
}

bool bell_scheduler_is_running(void)
{
    if (!lock_scheduler()) {
        return false;
    }
    bool active = running;
    pthread_mutex_unlock(&scheduler_mutex);
    return active;
}

esp_err_t bell_scheduler_start_manual(uint32_t duration_ms)
{
    if (!lock_scheduler()) {
        return ESP_FAIL;
    }
    observe_output();
    esp_err_t error = bell_output_start(duration_ms);
    if (error == ESP_OK) {
        automatic_ring = false;
        output_active = true;
    }
    pthread_mutex_unlock(&scheduler_mutex);
    return error;
}

esp_err_t bell_scheduler_stop_all(void)
{
    if (!lock_scheduler()) {
        return ESP_FAIL;
    }
    discard_pending();
    esp_err_t error = stop_output();
    pthread_mutex_unlock(&scheduler_mutex);
    return error;
}

esp_err_t bell_scheduler_begin_edit(void)
{
    if (!lock_scheduler()) {
        return ESP_FAIL;
    }
    ++changes_in_progress;
    ++revision;
    pthread_mutex_unlock(&scheduler_mutex);
    return ESP_OK;
}

static bool finish_edit(bell_scheduler_edit_t edit, int32_t id)
{
    if (!lock_scheduler()) {
        return false;
    }
    bool applied = true;
    bool sample_clock = running && edit != BELL_SCHEDULE_EDIT_FAILED;
#ifdef CONFIG_SMARTBELL_PROFILE_SCHEDULING
    bool sample_profile = edit == BELL_SCHEDULER_PROFILE_PERIOD_EDIT ||
                          edit == BELL_SCHEDULER_PROFILE_REFRESH || edit == BELL_SCHEDULER_TIMETABLE_CHANGED;
    uint32_t sample_revision = sample_profile ? ++revision : revision;
    sample_clock |= sample_profile;
#endif
    occurrence_t *entry = id > 0 ? find_occurrence(id, false) : NULL;
    if (edit == BELL_SCHEDULE_EDIT_DELETED || edit == BELL_SCHEDULE_EDIT_CLEARED ||
        edit == BELL_SCHEDULER_TIMETABLE_CHANGED) {
        discard_pending();
        if (edit == BELL_SCHEDULE_EDIT_CLEARED) {
            memset(occurrences, 0, sizeof(occurrences));
        } else if (entry != NULL) {
            *entry = (occurrence_t){0};
        }
        stop_automatic_output();
    } else if (edit == BELL_SCHEDULE_EDIT_SAVED && entry != NULL) {
        entry->pending = false;
    }
    pthread_mutex_unlock(&scheduler_mutex);

    rtc_datetime_t time;
    esp_err_t error = sample_clock ? rtc_driver_get_time(&time) : ESP_OK;

    if (!lock_scheduler()) {
        return false;
    }
#ifdef CONFIG_SMARTBELL_PROFILE_SCHEDULING
    if (sample_profile) {
        if (changes_in_progress == 1 && sample_revision == revision) {
            bool ready = bell_profile_scheduler_sample(error == ESP_OK ? &time : NULL);
            if (!ready || (error == ESP_OK && snapshot.active_profile_id > 0 &&
                           !bell_profiles_is_active_and_enabled(snapshot.active_profile_id))) {
                discard_pending();
                stop_automatic_output();
                if (error == ESP_OK && edit == BELL_SCHEDULER_PROFILE_PERIOD_EDIT) {
                    skip_minute_all = minute_key(wall_seconds(&time));
                }
            }
        } else {
            // Let the next tick resolve the profile if this command's RTC sample became stale.
            next_rtc_poll_us = 0;
            applied = false;
        }
    }
#endif
    if (sample_clock && running) {
        report_rtc_result(error);
        if (error != ESP_OK) {
            invalidate_clock();
        } else if (edit == BELL_SCHEDULE_EDIT_SAVED) {
            entry = find_occurrence(id, true);
            if (entry != NULL) {
                entry->skip_minute = minute_key(wall_seconds(&time));
            }
        } else if (edit == BELL_SCHEDULE_EDIT_DELETED || edit == BELL_SCHEDULE_EDIT_CLEARED ||
                   edit == BELL_SCHEDULER_TIMETABLE_CHANGED) {
            skip_minute_all = minute_key(wall_seconds(&time));
        }
    }
    --changes_in_progress;
    pthread_mutex_unlock(&scheduler_mutex);
    return applied;
}

void bell_scheduler_end_edit(bell_scheduler_edit_t edit, int32_t id)
{
    finish_edit(edit, id);
}

#ifdef CONFIG_SMARTBELL_PROFILE_SCHEDULING
esp_err_t bell_scheduler_refresh_profile(void)
{
    esp_err_t error = bell_scheduler_begin_edit();
    if (error != ESP_OK) {
        return error;
    }
    return finish_edit(BELL_SCHEDULER_PROFILE_REFRESH, 0) ? ESP_OK : ESP_ERR_INVALID_STATE;
}
#endif

esp_err_t bell_scheduler_set_time(const rtc_datetime_t *time)
{
    esp_err_t error = bell_scheduler_begin_edit();
    if (error != ESP_OK) {
        return error;
    }
    error = rtc_driver_set_time(time);
    bool sample_clock = error == ESP_OK && bell_scheduler_is_running();
#ifdef CONFIG_SMARTBELL_PROFILE_SCHEDULING
    sample_clock = error == ESP_OK;
#endif
    rtc_datetime_t actual;
    esp_err_t read_error = sample_clock ? rtc_driver_get_time(&actual) : ESP_OK;
    int64_t sample_us = esp_timer_get_time();

    if (!lock_scheduler()) {
        return ESP_FAIL;
    }
    if (error != ESP_ERR_INVALID_ARG) {
        invalidate_clock();
    }
#ifdef CONFIG_SMARTBELL_PROFILE_SCHEDULING
    if (error != ESP_ERR_INVALID_ARG) {
        ++revision;
        if (changes_in_progress == 1) {
            bell_profile_scheduler_sample(sample_clock && read_error == ESP_OK ? &actual : NULL);
            if (sample_clock && read_error == ESP_OK && snapshot.active_profile_id > 0 &&
                !bell_profiles_is_active_and_enabled(snapshot.active_profile_id)) {
                stop_automatic_output();
            }
        } else {
            next_rtc_poll_us = 0;
        }
    }
#endif
    if (sample_clock && running) {
        report_rtc_result(read_error);
        if (read_error == ESP_OK) {
            clock_usable = true;
            clock_second = wall_seconds(&actual);
            clock_sample_us = sample_us;
            skip_minute_all = minute_key(clock_second);
        }
    }
    --changes_in_progress;
    pthread_mutex_unlock(&scheduler_mutex);
    return error;
}

#endif
