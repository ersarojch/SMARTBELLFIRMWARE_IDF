#define _GNU_SOURCE
#include <assert.h>
#include <stdio.h>
#include <time.h>

#include "bell_commands.h"
#include "bell_json.h"
#include "bell_nvs_host_mock.h"
#include "bell_storage.h"
#include "calendar_events.h"
#include "test_case.h"

// Exercise the task's real service routine without a FreeRTOS thread or physical devices.
#include "bell_scheduler.c"

static int64_t simulated_us;
static int64_t wall_anchor_us;
static time_t wall_anchor;
static int64_t output_off_us;
static esp_err_t read_result;
static unsigned task_creates;
static unsigned rtc_reads;
static void (*during_rtc_read)(void);
static struct {
    int64_t started_us;
    uint32_t duration;
} rings[128];
static size_t ring_count;

static void set_clock(int year, int month, int day, int hour, int minute, int second)
{
    struct tm calendar = {.tm_year = year - 1900, .tm_mon = month - 1, .tm_mday = day,
                          .tm_hour = hour, .tm_min = minute, .tm_sec = second};
    wall_anchor = timegm(&calendar);
    wall_anchor_us = simulated_us;
}

int64_t esp_timer_get_time(void)
{
    return simulated_us;
}

esp_err_t rtc_driver_get_time(rtc_datetime_t *time)
{
    assert(pthread_mutex_trylock(&scheduler_mutex) == 0);
    pthread_mutex_unlock(&scheduler_mutex);
    ++rtc_reads;
    if (read_result != ESP_OK) {
        return read_result;
    }
    time_t stamp = wall_anchor + (simulated_us - wall_anchor_us) / 1000000;
    struct tm calendar;
    assert(gmtime_r(&stamp, &calendar) == &calendar);
    *time = (rtc_datetime_t){.year = calendar.tm_year + 1900, .month = calendar.tm_mon + 1,
                             .day = calendar.tm_mday, .hour = calendar.tm_hour,
                             .minute = calendar.tm_min, .second = calendar.tm_sec,
                             .day_of_week = calendar.tm_wday};
    if (during_rtc_read != NULL) {
        void (*hook)(void) = during_rtc_read;
        during_rtc_read = NULL;
        hook();
    }
    return ESP_OK;
}

esp_err_t rtc_driver_set_time(const rtc_datetime_t *time)
{
    assert(pthread_mutex_trylock(&scheduler_mutex) == 0);
    pthread_mutex_unlock(&scheduler_mutex);
    set_clock(time->year, time->month, time->day, time->hour, time->minute, time->second);
    return ESP_OK;
}

bool bell_output_is_ringing(void)
{
    return simulated_us < output_off_us;
}

esp_err_t bell_output_start(uint32_t duration)
{
    assert(duration >= BELL_MIN_DURATION_MS && duration <= BELL_MAX_DURATION_MS);
    if (bell_output_is_ringing()) {
        return ESP_ERR_INVALID_STATE;
    }
    assert(ring_count < sizeof(rings) / sizeof(rings[0]));
    rings[ring_count].started_us = simulated_us;
    rings[ring_count++].duration = duration;
    output_off_us = simulated_us + (int64_t)duration * 1000;
    return ESP_OK;
}

esp_err_t bell_output_stop(void)
{
    output_off_us = simulated_us;
    return ESP_OK;
}

TaskHandle_t xTaskCreateStatic(void (*entry)(void *), const char *name, uint32_t stack_bytes, void *arg,
                               UBaseType_t priority, StackType_t *stack, StaticTask_t *buffer)
{
    assert(entry != NULL && strcmp(name, "bell_scheduler") == 0 && arg == NULL);
    assert(stack_bytes == sizeof(worker_stack) && priority == BELL_SCHEDULER_PRIORITY);
    assert(stack != NULL && buffer != NULL && ++task_creates == 1);
    return buffer;
}

void xTaskNotifyGive(TaskHandle_t task)
{
    assert(task == &worker_buffer);
}

TickType_t xTaskGetTickCount(void) { abort(); }
BaseType_t xTaskDelayUntil(TickType_t *wake, TickType_t ticks) { (void)wake; (void)ticks; abort(); }
void vTaskDelay(TickType_t ticks) { (void)ticks; abort(); }
uint32_t ulTaskNotifyTake(BaseType_t clear, TickType_t ticks) { (void)clear; (void)ticks; abort(); }
UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t task) { (void)task; abort(); }

static void expect(const char *request, const char *status, const char *message)
{
    static const bell_command_context_t context = {.transport = BELL_TRANSPORT_UART};
    char response[BELL_UART_MAX_RESPONSE_BYTES + 1];
    size_t length;
    assert(bell_commands_process(request, strlen(request), &context, response, sizeof(response), &length) == ESP_OK);
    if (strstr(response, status) == NULL || strstr(response, message) == NULL) {
        fprintf(stderr, "Unexpected reply to %s: %s\n", request, response);
        abort();
    }
    assert(strlen(response) == length);
}

static void advance(unsigned milliseconds)
{
    assert(milliseconds % BELL_SCHEDULER_TICK_MS == 0);
    for (unsigned step = 0; step < milliseconds; step += BELL_SCHEDULER_TICK_MS) {
        simulated_us += BELL_SCHEDULER_TICK_MS * 1000;
        service_scheduler();
    }
}

static void start(void)
{
    assert(bell_scheduler_start() == ESP_OK && bell_scheduler_is_running());
    service_scheduler();
}

static void fixture(int hour, int minute, int second)
{
    assert(bell_scheduler_stop() == ESP_OK && !bell_scheduler_is_running());
    assert(bell_scheduler_stop_all() == ESP_OK);
    expect("{\"cmd\":\"CLEAR_SCHEDULES\",\"confirm\":true}", "\"status\":\"success\"", "All schedules deleted from flash");
    expect("{\"cmd\":\"CLEAR_HOLIDAYS\",\"confirm\":true}", "\"status\":\"success\"", "All holidays deleted from flash");
    ring_count = 0;
    rtc_reads = 0;
    read_result = ESP_OK;
    set_clock(2026, 12, 15, hour, minute, second); // Tuesday
}

static void add_weekly(int id, int profile_id, int day, const char *clock, unsigned duration, bool enabled)
{
    char request[192];
    snprintf(request, sizeof(request),
             "{\"cmd\":\"ADD_SCHEDULE\",\"id\":%d,\"profile_id\":%d,\"type\":\"WEEKLY\",\"days\":[%d],"
             "\"time\":\"%s\",\"duration\":%u,\"enabled\":%s}", id, profile_id, day, clock, duration,
             enabled ? "true" : "false");
    expect(request, "\"status\":\"success\"", "added and saved to flash");
}

static void add_dates(int id, int profile_id, const char *clock, unsigned duration, const char *dates)
{
    char request[256];
    snprintf(request, sizeof(request),
             "{\"cmd\":\"ADD_SCHEDULE\",\"id\":%d,\"profile_id\":%d,\"type\":\"DATES\",\"dates\":%s,"
             "\"time\":\"%s\",\"duration\":%u}", id, profile_id, dates, clock, duration);
    expect(request, "\"status\":\"success\"", "added and saved to flash");
}

static void test_bench_gate(void)
{
    assert(bell_storage_init() == ESP_OK);
    mock_nvs_profiles = "{\"active_profile_id\":2,\"profiles\":[{\"id\":1,\"name\":\"Default\"},{\"id\":2,\"name\":\"Bench\"}]}";
    mock_nvs_holidays = "{\"corrupt\":true}";
    assert(bell_profiles_load() == ESP_OK && bell_schedule_load() == ESP_OK);
    assert(bell_holidays_load() == ESP_ERR_INVALID_RESPONSE);
    assert(bell_scheduler_init() == ESP_ERR_INVALID_STATE && bell_scheduler_start() == ESP_ERR_INVALID_STATE);
    expect("{\"cmd\":\"TEST_BELL\",\"duration\":1000}", "\"status\":\"success\"", "Manual LED test started");
    mock_nvs_holiday_read_error = ESP_ERR_NVS_TYPE_MISMATCH;
    assert(bell_holidays_load() == ESP_ERR_NVS_TYPE_MISMATCH);
    assert(bell_scheduler_init() == ESP_ERR_INVALID_STATE && task_creates == 0);
    mock_nvs_holiday_read_error = ESP_OK;
    mock_nvs_holidays = "[{\"id\":7,\"name\":\"Legacy\",\"type\":\"HOLIDAY\",\"dates\":[\"2026-12-20\"],\"enabled\":true}]";
    assert(bell_holidays_load() == ESP_OK && bell_scheduler_init() == ESP_OK);
    assert(mock_nvs_writes == 0 && mock_nvs_holiday_writes == 0 && task_creates == 0);
}

static void test_matching_and_queue(void)
{
    fixture(8, 59, 58);
    add_weekly(91, 2, 2, "09:00", 1100, true);
    add_dates(12, 2, "09:00", 1700, "[\"2026-12-17\",\"2026-12-15\"]");
    add_weekly(13, 1, 2, "09:00", 3000, true);
    add_weekly(14, 2, 2, "09:00", 3000, false);
    add_weekly(15, 2, 0, "09:00", 3000, true);
    add_dates(16, 2, "09:00", 3000, "[\"2026-12-16\"]");
    unsigned writes = mock_nvs_writes;
    start();
    advance(2000);
    assert(ring_count == 1 && rings[0].duration == 1100 && rtc_reads == 9);
    expect("{\"cmd\":\"TEST_BELL\",\"duration\":1400}", "\"status\":\"error\"", "Bell is already ringing");
    advance(1150);
    assert(!bell_output_is_ringing());
    expect("{\"cmd\":\"TEST_BELL\",\"duration\":1400}", "\"status\":\"success\"", "Manual LED test started");
    advance(1850);
    assert(ring_count == 2 && rings[1].duration == 1400);
    advance(350);
    assert(ring_count == 3 && rings[2].duration == 1700);
    assert(rings[2].started_us >= rings[1].started_us + 1900000);
    advance(4000);
    assert(ring_count == 3 && mock_nvs_writes == writes);
}

static void test_pending_crosses_minute(void)
{
    fixture(8, 59, 59);
    add_weekly(1, 2, 2, "09:00", 2000, true);
    add_weekly(2, 2, 2, "09:00", 3000, true);
    start();
    expect("{\"cmd\":\"TEST_BELL\",\"duration\":60000}", "\"status\":\"success\"", "Manual LED test started");
    advance(64000);
    assert(ring_count == 3 && rings[1].duration == 2000 && rings[2].duration == 3000);
    assert(rings[2].started_us >= wall_anchor_us + 61000000);
}

static void test_edits_stops_and_reuse(void)
{
    fixture(8, 59, 58);
    add_weekly(11, 2, 2, "09:00", 5000, true);
    add_weekly(12, 2, 2, "09:00", 1200, true);
    start();
    advance(2000);
    assert(ring_count == 1 && bell_output_is_ringing());
    expect("{\"cmd\":\"UPDATE_SCHEDULE\",\"id\":11,\"enabled\":false}", "\"status\":\"success\"", "updated and saved to flash");
    expect("{\"cmd\":\"UPDATE_SCHEDULE\",\"id\":12,\"enabled\":false}", "\"status\":\"success\"", "updated and saved to flash");
    assert(bell_output_is_ringing());
    add_weekly(13, 2, 2, "09:00", 2200, true);
    advance(6000);
    assert(ring_count == 1 && !bell_output_is_ringing());
    expect("{\"cmd\":\"TEST_BELL\",\"duration\":1000}", "\"status\":\"success\"", "Manual LED test started");
    expect("{\"cmd\":\"DELETE_SCHEDULE\",\"id\":13}", "\"status\":\"success\"", "deleted from flash");
    assert(bell_output_is_ringing());
    expect("{\"cmd\":\"STOP_BELL\"}", "\"status\":\"success\"", "pending rings cleared");

    fixture(8, 59, 58);
    add_weekly(11, 2, 2, "09:00", 5000, true);
    add_weekly(12, 2, 2, "09:00", 1200, true);
    start();
    advance(2000);
    expect("{\"cmd\":\"DELETE_SCHEDULE\",\"id\":12}", "\"status\":\"success\"", "deleted from flash");
    assert(ring_count == 1 && !bell_output_is_ringing());
    add_weekly(12, 2, 2, "09:01", 1300, true);
    advance(60000);
    assert(ring_count == 2 && rings[1].duration == 1300);
    expect("{\"cmd\":\"DELETE_SCHEDULE\",\"id\":12}", "\"status\":\"success\"", "deleted from flash");
    expect("{\"cmd\":\"SYNC_RTC\",\"datetime\":\"2026-12-15T08:59:58\"}", "\"status\":\"success\"", "RTC synchronized");
    add_weekly(12, 2, 2, "09:00", 1400, true);
    advance(2000);
    assert(ring_count == 3 && rings[2].duration == 1400);
}

static void test_clock_change_and_restart(void)
{
    fixture(8, 59, 58);
    add_weekly(11, 2, 2, "09:00", 3000, true);
    add_weekly(12, 2, 2, "09:00", 1200, true);
    start();
    advance(2000);
    expect("{\"cmd\":\"STOP_BELL\"}", "\"status\":\"success\"", "pending rings cleared");
    assert(!bell_output_is_ringing());
    expect("{\"cmd\":\"SYNC_RTC\",\"datetime\":\"2026-12-15T08:59:58\"}", "\"status\":\"success\"", "RTC synchronized");
    advance(3000);
    assert(ring_count == 1);
    expect("{\"cmd\":\"SYNC_RTC\",\"datetime\":\"2026-12-15T09:00:20\"}", "\"status\":\"success\"", "RTC synchronized");
    advance(1000);
    assert(bell_scheduler_stop() == ESP_OK);
    start();
    advance(1000);
    assert(ring_count == 1 && task_creates == 1);

    fixture(9, 0, 20);
    add_weekly(11, 2, 2, "09:00", 1000, true);
    start(); // No execution history for this freshly loaded schedule.
    advance(1000);
    assert(ring_count == 0);
    set_clock(2026, 12, 15, 9, 1, 0);
    advance(1000);
    assert(ring_count == 0);
}

static void test_rtc_loss_and_midnight(void)
{
    fixture(8, 59, 58);
    add_weekly(11, 2, 2, "09:00", 1000, true);
    add_weekly(12, 2, 2, "09:00", 1200, true);
    add_weekly(13, 2, 2, "09:01", 1300, true);
    start();
    advance(2000);
    assert(ring_count == 1);
    read_result = ESP_ERR_TIMEOUT;
    advance(1500);
    assert(!bell_output_is_ringing() && ring_count == 1);
    expect("{\"cmd\":\"GET_TIME\"}", "\"status\":\"error\"", "\"datetime\":null");
    expect("{\"cmd\":\"TEST_BELL\",\"duration\":1400}", "\"status\":\"success\"", "Manual LED test started");
    read_result = ESP_ERR_INVALID_RESPONSE;
    advance(1500);
    read_result = ESP_OK;
    advance(57000);
    assert(ring_count == 3 && rings[2].duration == 1300);

    fixture(0, 0, 0);
    set_clock(2028, 2, 28, 23, 59, 58);
    add_dates(11, 2, "00:00", 1500, "[\"2028-02-29\"]");
    add_weekly(12, 2, 2, "00:00", 1600, true);
    start();
    advance(5000);
    assert(ring_count == 2 && rings[0].duration == 1500 && rings[1].duration == 1600);

    fixture(0, 0, 0);
    set_clock(2026, 12, 19, 23, 59, 58);
    add_weekly(11, 2, 0, "00:00", 1500, true);
    start();
    advance(2500);
    assert(ring_count == 1 && rings[0].duration == 1500);
}

static void disable_during_read(void)
{
    expect("{\"cmd\":\"UPDATE_SCHEDULE\",\"id\":11,\"enabled\":false}", "\"status\":\"success\"", "updated and saved to flash");
}

static void test_edit_overlapping_rtc_read(void)
{
    fixture(8, 59, 58);
    add_weekly(11, 2, 2, "09:00", 1000, true);
    start();
    advance(1950);
    during_rtc_read = disable_during_read;
    advance(1000);
    assert(during_rtc_read == NULL && ring_count == 0);
}

static void test_profile_switch(void)
{
    fixture(8, 59, 58);
    add_weekly(11, 2, 2, "09:00", 60000, true);
    add_weekly(12, 2, 2, "09:00", 1500, true);
    add_weekly(13, 1, 2, "09:00", 2000, true);
    add_weekly(14, 1, 2, "09:01", 2500, true);
    unsigned schedule_writes = mock_nvs_writes;
    start();
    advance(2000);
    assert(ring_count == 1 && bell_output_is_ringing());
    expect("{\"cmd\":\"SET_ACTIVE_PROFILE\",\"id\":2}", "\"status\":\"success\"", "Active profile changed");
    assert(bell_output_is_ringing());
    expect("{\"cmd\":\"SET_ACTIVE_PROFILE\",\"id\":1}", "\"status\":\"success\"", "Active profile changed");
    assert(!bell_output_is_ringing());
    advance(2000);
    assert(ring_count == 1);
    advance(58000);
    assert(ring_count == 2 && rings[1].duration == 2500);
    advance(3000);
    expect("{\"cmd\":\"TEST_BELL\",\"duration\":4000}", "\"status\":\"success\"", "Manual LED test started");
    expect("{\"cmd\":\"SET_ACTIVE_PROFILE\",\"id\":2}", "\"status\":\"success\"", "Active profile changed");
    assert(bell_output_is_ringing() && mock_nvs_writes == schedule_writes);
    advance(4100);
    assert(ring_count == 3 && !bell_output_is_ringing());
}

static void switch_during_read(void)
{
    assert(bell_profiles_set_active(1).error == NULL);
}

static void test_profile_switch_overlapping_rtc_read(void)
{
    fixture(8, 59, 58);
    add_weekly(11, 2, 2, "09:00", 1200, true);
    add_weekly(12, 1, 2, "09:00", 1300, true);
    start();
    advance(1950);
    during_rtc_read = switch_during_read;
    advance(1000);
    assert(during_rtc_read == NULL && ring_count == 0 && bell_profiles_is_active_and_enabled(1));
    assert(bell_profiles_set_active(2).error == NULL);
}

static void test_uncertain_profile_commit_blocks_auto(void)
{
    fixture(8, 59, 58);
    add_weekly(11, 2, 2, "09:00", 60000, true);
    add_weekly(12, 2, 2, "09:00", 1500, true);
    start();
    advance(2000);
    assert(ring_count == 1 && bell_output_is_ringing());
    mock_nvs_commit_error = ESP_FAIL;
    expect("{\"cmd\":\"SET_ACTIVE_PROFILE\",\"id\":1}", "\"status\":\"error\"", "Flash save failed");
    mock_nvs_commit_error = ESP_OK;
    assert(!bell_output_is_ringing() && !bell_profiles_is_active_and_enabled(2));
    bell_profile_t profile;
    assert(bell_profiles_get_active(&profile) == ESP_OK && profile.id == 2);
    expect("{\"cmd\":\"SET_ACTIVE_PROFILE\",\"id\":1}", "\"status\":\"error\"", "Flash save failed");
    expect("{\"cmd\":\"UPDATE_SCHEDULE\",\"id\":11,\"enabled\":true}", "\"status\":\"error\"",
           "Profile storage state uncertain; restart required");
    advance(2000);
    assert(ring_count == 1);
    expect("{\"cmd\":\"TEST_BELL\",\"duration\":1000}", "\"status\":\"success\"", "Manual LED test started");
}

static const char add_blocking_holiday[] = "{\"cmd\":\"ADD_HOLIDAY\",\"id\":7,\"name\":\"Bench\",\"type\":\"HOLIDAY\","
                                          "\"dates\":[\"2026-12-15\"]}";

static void test_global_suppression_and_manual_ring(void)
{
    fixture(8, 59, 58);
    add_weekly(11, 2, 2, "09:00", 1000, true);
    add_dates(12, 2, "09:00", 1500, "[\"2026-12-15\"]");
    add_weekly(13, 1, 2, "09:01", 1800, true);
    expect(add_blocking_holiday, "\"status\":\"success\"", "added and saved to flash");
    start();
    advance(2000);
    assert(ring_count == 0 && last_holiday_status == BELL_HOLIDAYS_BLOCKED_HOLIDAY);
    expect("{\"cmd\":\"TEST_BELL\",\"duration\":1000}", "\"status\":\"success\"", "Manual LED test started");
    expect("{\"cmd\":\"SET_ACTIVE_PROFILE\",\"id\":1}", "\"status\":\"success\"", "Active profile changed");
    advance(60000);
    assert(ring_count == 1 && !bell_output_is_ringing());
    assert(bell_profiles_set_active(2).error == NULL);
}

static void test_holiday_change_during_ringing(void)
{
    fixture(8, 59, 58);
    add_weekly(11, 2, 2, "09:00", 20000, true);
    add_dates(12, 2, "09:00", 1500, "[\"2026-12-15\"]");
    add_weekly(13, 2, 2, "09:01", 1700, true);
    start();
    advance(2000);
    assert(ring_count == 1 && bell_output_is_ringing());
    expect(add_blocking_holiday, "\"status\":\"success\"", "added and saved to flash");
    assert(!bell_output_is_ringing());
    expect("{\"cmd\":\"TEST_BELL\",\"duration\":1000}", "\"status\":\"success\"", "Manual LED test started");
    expect("{\"cmd\":\"UPDATE_HOLIDAY\",\"id\":7,\"enabled\":false}", "\"status\":\"success\"", "updated and saved to flash");
    assert(bell_output_is_ringing());
    advance(2000);
    assert(!bell_output_is_ringing() && ring_count == 2);
    advance(58000);
    assert(ring_count == 3 && rings[2].duration == 1700 && bell_output_is_ringing());
    unsigned before = mock_nvs_holiday_writes;
    expect("{\"cmd\":\"UPDATE_HOLIDAY\",\"id\":7,\"enabled\":false}", "\"status\":\"success\"", "updated and saved to flash");
    assert(mock_nvs_holiday_writes == before && !bell_output_is_ringing());
}

static void test_vacation_boundary(void)
{
    fixture(23, 58, 58);
    add_dates(11, 2, "23:59", 1000, "[\"2026-12-15\"]");
    add_dates(12, 2, "00:00", 1600, "[\"2026-12-16\"]");
    expect("{\"cmd\":\"ADD_HOLIDAY\",\"id\":8,\"name\":\"Vacation\",\"type\":\"VACATION\","
           "\"start_date\":\"2026-12-14\",\"end_date\":\"2026-12-15\"}", "\"status\":\"success\"", "added and saved to flash");
    start();
    advance(2000);
    assert(ring_count == 0 && last_holiday_status == BELL_HOLIDAYS_BLOCKED_VACATION);
    advance(60000);
    assert(ring_count == 1 && rings[0].duration == 1600 && last_holiday_status == BELL_HOLIDAYS_ALLOWED);

    fixture(23, 58, 58);
    add_dates(11, 2, "23:59", 2000, "[\"2026-12-15\"]");
    add_dates(12, 2, "23:59", 3000, "[\"2026-12-15\"]");
    add_dates(13, 2, "00:00", 3500, "[\"2026-12-16\"]");
    expect("{\"cmd\":\"ADD_HOLIDAY\",\"id\":8,\"name\":\"Vacation\",\"type\":\"VACATION\","
           "\"start_date\":\"2026-12-16\",\"end_date\":\"2026-12-16\"}", "\"status\":\"success\"", "added and saved to flash");
    start();
    expect("{\"cmd\":\"TEST_BELL\",\"duration\":60000}", "\"status\":\"success\"", "Manual LED test started");
    advance(62000);
    // The ring begun before midnight finishes. The other queued ring and the new match stay silent.
    assert(ring_count == 2 && rings[1].duration == 2000 && bell_output_is_ringing());
    advance(5000);
    assert(ring_count == 2 && !bell_output_is_ringing() && last_holiday_status == BELL_HOLIDAYS_BLOCKED_VACATION);
}

static void add_holiday_during_read(void)
{
    expect(add_blocking_holiday, "\"status\":\"success\"", "added and saved to flash");
}

static void test_holiday_edit_overlapping_rtc_read(void)
{
    fixture(8, 59, 58);
    add_weekly(11, 2, 2, "09:00", 1000, true);
    start();
    advance(1950);
    during_rtc_read = add_holiday_during_read;
    advance(1000);
    assert(during_rtc_read == NULL && ring_count == 0 && last_holiday_status == BELL_HOLIDAYS_BLOCKED_HOLIDAY);
}

static void test_uncertain_holiday_commit(void)
{
    fixture(8, 59, 58);
    add_weekly(11, 2, 2, "09:00", 20000, true);
    add_weekly(12, 2, 2, "09:00", 1500, true);
    start();
    advance(2000);
    assert(ring_count == 1 && bell_output_is_ringing());
    mock_nvs_commit_error = ESP_FAIL;
    expect(add_blocking_holiday, "\"status\":\"error\"", "Flash save failed");
    mock_nvs_commit_error = ESP_OK;
    assert(!bell_output_is_ringing() && !bell_holidays_ready() && bell_holidays_load() == ESP_ERR_INVALID_STATE);
    assert(bell_holidays_check_date(20261215) == BELL_HOLIDAYS_UNAVAILABLE);
    bell_holiday_t holiday;
    assert(bell_holidays_get(7, &holiday) == ESP_ERR_NOT_FOUND);
    expect(add_blocking_holiday, "\"status\":\"error\"", "Flash save failed");
    advance(2000);
    assert(ring_count == 1 && last_holiday_status == BELL_HOLIDAYS_UNAVAILABLE);
    expect("{\"cmd\":\"TEST_BELL\",\"duration\":1000}", "\"status\":\"success\"", "Manual LED test started");
}

static void test_new_year_and_missed_schedule(void)
{
    fixture(0, 0, 0);
    set_clock(2026, 12, 31, 23, 59, 58);
    add_dates(41, 2, "23:58", 1300, "[\"2026-12-31\"]");
    add_dates(42, 2, "00:00", 1800, "[\"2027-01-01\"]");
    start();
    advance(63000);
    assert(ring_count == 1 && rings[0].duration == 1800);
    assert(rings[0].started_us - wall_anchor_us >= 2000000 && rings[0].started_us - wall_anchor_us < 2250000);
}

static void test_accelerated_calendar(void)
{
    enum { SIMULATED_DAYS = 32 };
    const int64_t minute_us = 60000000;
    const int64_t end_us = SIMULATED_DAYS * INT64_C(86400000000);
    fixture(0, 0, 0);
    set_clock(2028, 2, 1, 0, 0, 0);
    for (unsigned weekday = 0; weekday < 7; ++weekday) {
        add_weekly(10 + weekday, 2, weekday, "06:00", 1100 + 10 * weekday, true);
    }
    expect("{\"cmd\":\"ADD_SCHEDULE\",\"id\":30,\"profile_id\":2,\"type\":\"WEEKLY\",\"days\":[1,3,5],"
           "\"time\":\"06:00\",\"duration\":1700}", "\"status\":\"success\"", "added and saved to flash");
    add_dates(31, 2, "12:20", 1800, "[\"2028-02-04\",\"2028-02-12\",\"2028-02-29\",\"2028-03-01\"]");
    add_dates(32, 2, "00:00", 1900, "[\"2028-02-29\",\"2028-03-01\"]");
    add_weekly(33, 1, 2, "06:00", 2000, true);
    add_weekly(34, 2, 2, "06:00", 2100, false);
    expect("{\"cmd\":\"ADD_HOLIDAY\",\"id\":91,\"name\":\"Holiday\",\"type\":\"HOLIDAY\","
           "\"dates\":[\"2028-02-04\",\"2028-02-16\"]}", "\"status\":\"success\"", "added and saved to flash");
    expect("{\"cmd\":\"ADD_HOLIDAY\",\"id\":92,\"name\":\"Vacation\",\"type\":\"VACATION\","
           "\"start_date\":\"2028-02-10\",\"end_date\":\"2028-02-12\"}",
           "\"status\":\"success\"", "added and saved to flash");
    start();
    // Deliberately sample out of phase with the RTC second boundary.
    for (int64_t offset = 125000; offset < end_us; offset += BELL_SCHEDULER_RTC_POLL_MS * 1000) {
        simulated_us = wall_anchor_us + offset;
        service_scheduler();
    }

    const size_t expected_count = sizeof(expected_calendar_pulses) / sizeof(expected_calendar_pulses[0]);
    bool seen[sizeof(expected_calendar_pulses) / sizeof(expected_calendar_pulses[0])] = {0};
    unsigned missing = 0, duplicates = 0, unexpected = 0, out_of_order = 0;
    uint32_t max_first_delay_us = 0;
    int64_t previous_minute = -1;
    for (size_t i = 0; i < ring_count; ++i) {
        int64_t elapsed = rings[i].started_us - wall_anchor_us;
        int64_t minute = elapsed / minute_us;
        if (minute != previous_minute && elapsed % minute_us > max_first_delay_us) {
            max_first_delay_us = (uint32_t)(elapsed % minute_us);
        }
        previous_minute = minute;
        size_t match = 0;
        while (match < expected_count && (expected_calendar_pulses[match].minute != minute ||
               expected_calendar_pulses[match].duration_ms != rings[i].duration)) {
            ++match;
        }
        if (match == expected_count) {
            ++unexpected;
        } else if (seen[match]) {
            ++duplicates;
        } else {
            seen[match] = true;
            out_of_order += match != i;
        }
    }
    for (size_t i = 0; i < expected_count; ++i) {
        missing += !seen[i];
    }
    printf("METRIC {\"scheduler_days\":%u,\"scheduler_samples\":%u,\"expected_rings\":%zu,\"actual_rings\":%zu,"
           "\"missing_rings\":%u,\"duplicates\":%u,\"unexpected_rings\":%u,\"out_of_order\":%u,\"max_first_ring_delay_us\":%u}\n",
           SIMULATED_DAYS, rtc_reads, expected_count, ring_count, missing, duplicates, unexpected, out_of_order, max_first_delay_us);
    fflush(stdout);
    assert(!missing && !duplicates && !unexpected && !out_of_order);
    assert(max_first_delay_us < BELL_SCHEDULER_RTC_POLL_MS * 1000);
}

#ifdef CONFIG_SMARTBELL_PROFILE_SCHEDULING
#include "m24_profile_scheduler_cases.h"
#else
static void test_profile_feature_disabled(void)
{
    mock_nvs_profile_sched = "[1,1,[[1,2,20261215,0,20261216,0,true]]]";
    expect("{\"cmd\":\"GET_PROFILE_SCHEDULER_STATUS\"}", "\"status\":\"error\"", "Unknown command");
    expect("{\"cmd\":\"SET_ACTIVE_PROFILE\",\"id\":1}", "\"status\":\"success\"", "Active profile changed");
    expect("{\"cmd\":\"GET_PROFILES\"}", "\"status\":\"success\"", "\"active_profile_id\":1");
    expect("{\"cmd\":\"ADD_SCHEDULE\",\"id\":4,\"type\":\"WEEKLY\",\"days\":[2],\"time\":\"09:00\",\"duration\":1000}",
           "\"status\":\"success\"", "saved to flash");
    assert(mock_nvs_profile_sched_writes == 0 && strstr(mock_nvs_profile_sched, "[1,1,[[1,2,") != NULL);
}
#endif

int main(int argc, char **argv)
{
    RUN_CASE(test_bench_gate);
#ifdef CONFIG_SMARTBELL_PROFILE_SCHEDULING
    if (argc == 2) {
        return run_profile_scheduler_cases(argv[1]);
    }
#else
    if (argc == 2 && strcmp(argv[1], "profile-disabled") == 0) {
        RUN_CASE(test_profile_feature_disabled);
        return 0;
    }
#endif
    if (argc == 2 && strcmp(argv[1], "uncertain-holiday") == 0) {
        RUN_CASE(test_uncertain_holiday_commit);
        return 0;
    }
    if (argc == 2 && strcmp(argv[1], "calendar") == 0) {
        RUN_CASE(test_accelerated_calendar);
        return 0;
    }
    assert(argc == 1);
    RUN_CASE(test_matching_and_queue);
    RUN_CASE(test_pending_crosses_minute);
    RUN_CASE(test_edits_stops_and_reuse);
    RUN_CASE(test_clock_change_and_restart);
    RUN_CASE(test_rtc_loss_and_midnight);
    RUN_CASE(test_edit_overlapping_rtc_read);
    RUN_CASE(test_profile_switch);
    RUN_CASE(test_profile_switch_overlapping_rtc_read);
    RUN_CASE(test_global_suppression_and_manual_ring);
    RUN_CASE(test_holiday_change_during_ringing);
    RUN_CASE(test_vacation_boundary);
    RUN_CASE(test_holiday_edit_overlapping_rtc_read);
    RUN_CASE(test_new_year_and_missed_schedule);
    RUN_CASE(test_uncertain_profile_commit_blocks_auto);
    puts("SmartBell scheduler tests passed.");
}
