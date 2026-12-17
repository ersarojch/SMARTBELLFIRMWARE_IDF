// Run in independent host processes when a case needs a fresh or faulted NVS state.
#define M24_OK "\"status\":\"success\""
#define M24_ERROR "\"status\":\"error\""
#define M24_STATUS "{\"cmd\":\"GET_PROFILE_SCHEDULER_STATUS\"}"
#define M24_ADD "{\"cmd\":\"ADD_PROFILE_SCHEDULE\",\"profile_id\":1,\"start_date\":\"2026-12-15\"," \
                "\"start_time\":\"09:00:00\",\"end_date\":\"2026-12-15\",\"end_time\":\"09:01:00\""

static cJSON *m24_reply(const char *request)
{
    static const bell_command_context_t context = {.transport = BELL_TRANSPORT_UART};
    char response[BELL_UART_MAX_RESPONSE_BYTES + 1];
    size_t length;
    assert(bell_commands_process(request, strlen(request), &context, response, sizeof(response), &length) == ESP_OK);
    cJSON *reply = bell_json_parse(response, length);
    assert(cJSON_IsObject(reply));
    const char *status = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(reply, "status"));
    if (status == NULL || strcmp(status, "success") != 0) {
        fprintf(stderr, "Unexpected reply to %s: %s\n", request, response);
        abort();
    }
    return reply;
}

static int m24_number(const cJSON *object, const char *key)
{
    const cJSON *field = cJSON_GetObjectItemCaseSensitive(object, key);
    assert(bell_json_is_int(field));
    return field->valueint;
}

static void m24_string(const cJSON *object, const char *key, const char *value)
{
    const char *observed = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(object, key));
    assert(observed != NULL && strcmp(observed, value) == 0);
}

static void m24_selection(int default_id, int effective_id, int activation)
{
    cJSON *status = m24_reply(M24_STATUS);
    assert(m24_number(status, "default_profile_id") == default_id);
    if (m24_number(status, "active_profile_id") != effective_id) {
        fprintf(stderr, "Expected profile %d at %s, received %d\n", effective_id,
                cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(status, "datetime")),
                m24_number(status, "active_profile_id"));
    }
    assert(m24_number(status, "active_profile_id") == effective_id);
    m24_string(status, "source", activation == 0 ? "DEFAULT" : "SCHEDULED");
    if (activation == 0) {
        assert(cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(status, "activation_id")));
        assert(cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(status, "activation_end")));
    } else {
        assert(m24_number(status, "activation_id") == activation);
    }
    cJSON_Delete(status);
}

static int m24_add(int profile, const char *date, const char *begin, const char *end_date, const char *end, bool enabled)
{
    char request[224];
    int size = snprintf(request, sizeof(request),
                        "{\"cmd\":\"ADD_PROFILE_SCHEDULE\",\"profile_id\":%d,\"start_date\":\"%s\","
                        "\"start_time\":\"%s\",\"end_date\":\"%s\",\"end_time\":\"%s\",\"enabled\":%s}",
                        profile, date, begin, end_date, end, enabled ? "true" : "false");
    assert(size > 0 && (size_t)size < sizeof(request));
    cJSON *reply = m24_reply(request);
    int id = m24_number(reply, "id");
    cJSON_Delete(reply);
    return id;
}

static void m24_edit(const char *command, int id, const char *fields, const char *status, const char *message)
{
    char request[192];
    int size = snprintf(request, sizeof(request), "{\"cmd\":\"%s\",\"id\":%d%s}", command, id, fields);
    assert(size > 0 && (size_t)size < sizeof(request));
    expect(request, status, message);
}

static void m24_remove(int id)
{
    m24_edit("DELETE_PROFILE_SCHEDULE", id, "", M24_OK, "Profile activation period deleted");
}

static void m24_fallback_and_legacy_list(void)
{
    fixture(8, 59, 58);
    start();
    m24_selection(2, 2, 0);
    expect("{\"cmd\":\"GET_DEFAULT_PROFILE\"}", M24_OK, "\"profile_id\":2,\"name\":\"Bench\"");
    expect("{\"cmd\":\"GET_PROFILE_SCHEDULES\"}", M24_OK, "\"count\":0,\"total\":0,\"next_after_id\":null");
    expect("{\"cmd\":\"SET_ACTIVE_PROFILE\",\"id\":1}", M24_OK, "Active profile changed");
    expect("{\"cmd\":\"SET_ACTIVE_PROFILE\",\"id\":2}", M24_OK, "Active profile changed");
    expect("{\"cmd\":\"ADD_SCHEDULE\",\"id\":6,\"type\":\"WEEKLY\",\"days\":[2],\"time\":\"08:00\",\"duration\":1000}",
           M24_OK, "saved to flash");
    expect("{\"cmd\":\"GET_SCHEDULES\"}", M24_OK, "\"active_profile_id\":2,\"profile_id\":2,\"count\":1");
    assert(mock_nvs_profile_sched == NULL && mock_nvs_profile_sched_writes == 0);
}

static void m24_future_and_exact_adjacent_boundaries(void)
{
    expect("{\"cmd\":\"ADD_PROFILE\",\"id\":3,\"name\":\"Winter\"}", M24_OK, "saved to flash");
    int exam = m24_add(1, "2026-12-15", "09:00:00", "2026-12-15", "09:00:02", true);
    int winter = m24_add(3, "2026-12-15", "09:00:02", "2026-12-15", "09:00:04", true);
    int exam_again = m24_add(1, "2026-12-15", "10:00:00", "2026-12-15", "10:00:05", true);
    unsigned writes = mock_nvs_profile_sched_writes;
    unsigned profile_writes = mock_nvs_profile_writes;
    assert(exam == 1 && winter == 2 && exam_again == 3);
    m24_selection(2, 2, 0);
    cJSON *status = m24_reply(M24_STATUS);
    assert(m24_number(cJSON_GetObjectItemCaseSensitive(status, "next_activation"), "id") == exam);
    assert(m24_number(status, "enabled_count") == 3);
    cJSON_Delete(status);
    advance(1950);
    m24_selection(2, 2, 0);
    advance(50);
    m24_selection(2, 1, exam);
    expect(M24_STATUS, M24_OK, "\"activation_end\":\"2026-12-15T09:00:02\"");
    expect("{\"cmd\":\"GET_PROFILES\"}", M24_OK, "\"active_profile_id\":1");
    expect("{\"cmd\":\"GET_SCHEDULES\"}", M24_OK, "\"active_profile_id\":1,\"profile_id\":1,\"count\":0");
    advance(2000);
    m24_selection(2, 3, winter);
    advance(2000);
    m24_selection(2, 2, 0);
    assert(ring_count == 0 && mock_nvs_profile_sched_writes == writes && mock_nvs_profile_writes == profile_writes);
    m24_edit("GET_PROFILE_SCHEDULE", exam, "", M24_OK, "\"start_time\":\"09:00:00\"");
}

static void m24_overlap_disable_and_enable(void)
{
    unsigned writes = mock_nvs_profile_sched_writes;
    expect(M24_ADD "}", M24_ERROR, "Overlapping enabled profile activation period");
    int ignored = m24_add(1, "2026-12-15", "09:00:00", "2026-12-15", "09:01:00", false);
    m24_selection(2, 2, 0);
    m24_edit("ENABLE_PROFILE_SCHEDULE", ignored, ",\"enabled\":true", M24_ERROR, "Overlapping enabled");
    m24_edit("UPDATE_PROFILE_SCHEDULE", ignored, ",\"enabled\":true", M24_ERROR, "Overlapping enabled");
    m24_edit("ENABLE_PROFILE_SCHEDULE", ignored, ",\"enabled\":false", M24_OK, "period disabled");
    assert(mock_nvs_profile_sched_writes == writes + 1);
    m24_edit("GET_PROFILE_SCHEDULE", ignored, "", M24_OK, "\"enabled\":false");
    m24_remove(ignored);
}

static void m24_edit_live_activation_and_fallback(void)
{
    int live_id = m24_add(1, "2026-12-15", "09:00:04", "2026-12-15", "09:30:00", false);
    m24_selection(2, 2, 0);
    m24_edit("ENABLE_PROFILE_SCHEDULE", live_id, ",\"enabled\":true", M24_OK, "period enabled");
    m24_selection(2, 1, live_id);
    unsigned profile_writes = mock_nvs_profile_writes;
    expect("{\"cmd\":\"SET_ACTIVE_PROFILE\",\"id\":3}", M24_ERROR, "use SET_DEFAULT_PROFILE");
    assert(mock_nvs_profile_writes == profile_writes);
    expect("{\"cmd\":\"SET_DEFAULT_PROFILE\",\"profile_id\":3}", M24_OK, "Default profile saved to flash");
    m24_selection(3, 1, live_id);
    expect("{\"cmd\":\"UPDATE_PROFILE\",\"id\":3,\"enabled\":false}", M24_ERROR, "Cannot disable the default profile");
    m24_edit("UPDATE_PROFILE_SCHEDULE", live_id, ",\"profile_id\":2", M24_OK, "period updated");
    m24_selection(3, 2, live_id);
    expect("{\"cmd\":\"UPDATE_PROFILE\",\"id\":2,\"enabled\":false}", M24_ERROR, "Cannot disable the active profile");
    m24_remove(live_id);
    m24_selection(3, 3, 0);
    expect("{\"cmd\":\"SET_ACTIVE_PROFILE\",\"id\":2}", M24_OK, "Active profile changed");
    m24_selection(2, 2, 0);
}

static void m24_validate_requests_and_references(void)
{
    expect("{\"cmd\":\"ADD_PROFILE_SCHEDULE\",\"id\":4}", M24_ERROR, "Firmware assigns");
    expect("{\"cmd\":\"ADD_PROFILE_SCHEDULE\",\"profile_id\":\"1\"}", M24_ERROR, "positive integer");
    expect("{\"cmd\":\"ADD_PROFILE_SCHEDULE\",\"profile_id\":1}", M24_ERROR, "both date/time endpoints");
    expect("{\"cmd\":\"ADD_PROFILE_SCHEDULE\",\"start_date\":\"2025-02-29\"}", M24_ERROR, "valid local date");
    expect("{\"cmd\":\"ADD_PROFILE_SCHEDULE\",\"start_date\":\"2100-01-01\"}", M24_ERROR, "valid local date");
    expect("{\"cmd\":\"ADD_PROFILE_SCHEDULE\",\"start_time\":\"24:00:00\"}", M24_ERROR, "valid local time");
    expect("{\"cmd\":\"ADD_PROFILE_SCHEDULE\",\"start_time\":\"10:00\"}", M24_ERROR, "valid local time");
    expect("{\"cmd\":\"ADD_PROFILE_SCHEDULE\",\"profile_id\":1,\"start_date\":\"2026-12-15\","
           "\"start_time\":\"09:00:00\",\"end_date\":\"2026-12-15\",\"end_time\":\"09:00:00\"}", M24_ERROR, "later than start");
    expect("{\"cmd\":\"ADD_PROFILE_SCHEDULE\",\"profile_id\":99,\"start_date\":\"2026-12-15\","
           "\"start_time\":\"09:00:00\",\"end_date\":\"2026-12-15\",\"end_time\":\"09:02:00\"}", M24_ERROR, "Profile not found");
    expect("{\"cmd\":\"ADD_PROFILE_SCHEDULE\",\"enabled\":1}", M24_ERROR, "true or false");
    expect("{\"cmd\":\"ADD_PROFILE_SCHEDULE\",\"profile_id\":1,\"profile_id\":2}", M24_ERROR, "Invalid JSON command");
    expect("{\"cmd\":\"ADD_PROFILE_SCHEDULE\",", M24_ERROR, "\"cmd\":\"UNKNOWN\"");
    expect("{\"cmd\":\"GET_PROFILE_SCHEDULES\",\"after_id\":-1}", M24_ERROR, "nonnegative integer");
    expect("{\"cmd\":\"GET_PROFILE_SCHEDULES\",\"limit\":17}", M24_ERROR, "1 to 16");
    expect("{\"cmd\":\"GET_PROFILE_SCHEDULE\",\"id\":2.1}", M24_ERROR, "positive id");
    expect("{\"cmd\":\"SET_DEFAULT_PROFILE\",\"profile_id\":0}", M24_ERROR, "positive integer");
    m24_edit("GET_PROFILE_SCHEDULE", 2147483647, "", M24_ERROR, "ID not found");
    expect("{\"cmd\":\"DELETE_PROFILE\",\"id\":3}", M24_ERROR, "referenced by an activation period");
    int disabled_ref = m24_add(3, "2026-12-15", "06:00:00", "2026-12-15", "06:01:00", false);
    m24_remove(2); // A disabled, expired reference also protects its profile.
    expect("{\"cmd\":\"DELETE_PROFILE\",\"id\":3}", M24_ERROR, "referenced by an activation period");
    m24_remove(disabled_ref);
    expect("{\"cmd\":\"DELETE_PROFILE\",\"id\":3}", M24_OK, "deleted from flash");
}

static void m24_legacy_schedule_scope_and_ble(void)
{
    expect("{\"cmd\":\"ADD_SCHEDULE\",\"id\":4,\"type\":\"WEEKLY\",\"days\":[2],\"time\":\"09:00\",\"duration\":1000}",
           M24_ERROR, "profile_id is required");
    m24_edit("UPDATE_SCHEDULE", 6, ",\"profile_id\":1", M24_ERROR, "Moving a schedule requires expected_profile_id");
    m24_edit("UPDATE_SCHEDULE", 6, ",\"profile_id\":1,\"expected_profile_id\":1", M24_ERROR, "no longer belongs");
    m24_edit("UPDATE_SCHEDULE", 6, ",\"enabled\":false", M24_OK, "saved to flash");
    m24_edit("UPDATE_SCHEDULE", 6, ",\"profile_id\":1,\"expected_profile_id\":2", M24_OK, "saved to flash");
    expect("{\"cmd\":\"GET_SCHEDULES\",\"profile_id\":1}", M24_OK, "\"active_profile_id\":2,\"profile_id\":1,\"count\":1");

    bell_command_context_t ble = {.transport = BELL_TRANSPORT_BLE, .pin_change_required = true};
    char response[700];
    size_t length;
    assert(bell_commands_process(M24_STATUS, strlen(M24_STATUS), &ble, response, sizeof(response), &length) ==
           ESP_ERR_INVALID_STATE && length == 0);
    ble.authenticated = true;
    assert(bell_commands_process(M24_STATUS, strlen(M24_STATUS), &ble, response, sizeof(response), &length) == ESP_OK);
    assert(strstr(response, "Change default pairing PIN first") != NULL);
    ble.pin_change_required = false;
    assert(bell_commands_process(M24_STATUS, strlen(M24_STATUS), &ble, response, sizeof(response), &length) == ESP_OK);
    assert(strstr(response, M24_OK) != NULL && strstr(response, "\"active_profile_id\":2") != NULL);
}

static void m24_leap_day_month_and_year(void)
{
    fixture(8, 0, 0);
    int leap = m24_add(1, "2028-02-29", "23:59:59", "2028-03-01", "00:00:01", true);
    int year = m24_add(1, "2028-12-31", "23:59:59", "2029-01-01", "00:00:01", true);
    set_clock(2028, 2, 29, 23, 59, 58);
    start();
    m24_selection(2, 2, 0);
    advance(1000);
    m24_selection(2, 1, leap);
    advance(1000);
    expect(M24_STATUS, M24_OK, "\"datetime\":\"2028-03-01T00:00:00\"");
    m24_selection(2, 1, leap);
    advance(1000);
    m24_selection(2, 2, 0);
    expect("{\"cmd\":\"SYNC_RTC\",\"datetime\":\"2028-12-31T23:59:58\"}", M24_OK, "RTC synchronized");
    advance(2000);
    m24_selection(2, 1, year);
    expect(M24_STATUS, M24_OK, "\"datetime\":\"2029-01-01T00:00:00\"");
    advance(1000);
    m24_selection(2, 2, 0);
    assert(ring_count == 0);
}

static void m24_rtc_adjustments_restart_and_invalid_time(void)
{
    fixture(8, 59, 58);
    int id = m24_add(1, "2026-12-15", "09:00:00", "2026-12-15", "09:05:00", true);
    add_weekly(70, 1, 2, "09:00", 2000, true);
    add_weekly(71, 2, 2, "09:06", 2000, true);
    start();
    expect("{\"cmd\":\"SYNC_RTC\",\"datetime\":\"2026-12-15T09:00:00\"}", M24_OK, "RTC synchronized");
    m24_selection(2, 1, id);
    advance(1000);
    assert(ring_count == 0);
    expect("{\"cmd\":\"SYNC_RTC\",\"datetime\":\"2026-12-15T08:59:55\"}", M24_OK, "RTC synchronized");
    m24_selection(2, 2, 0);
    advance(5000);
    assert(ring_count == 1 && rings[0].duration == 2000);
    read_result = ESP_ERR_INVALID_RESPONSE;
    advance(1000);
    expect(M24_STATUS, M24_OK, "\"rtc_valid\":false,\"datetime\":null");
    m24_selection(2, 2, 0);
    read_result = ESP_OK;
    advance(2000);
    m24_selection(2, 1, id);
    assert(ring_count == 1);

    assert(bell_scheduler_stop() == ESP_OK);
    assert(bell_profiles_load() == ESP_OK && bell_profile_scheduler_load() == ESP_OK);
    assert(bell_scheduler_refresh_profile() == ESP_OK);
    start();
    m24_selection(2, 1, id);
    advance(1000);
    assert(ring_count == 1);
    assert(bell_scheduler_stop() == ESP_OK);
    set_clock(2026, 12, 15, 9, 6, 0);
    assert(bell_profiles_load() == ESP_OK && bell_profile_scheduler_load() == ESP_OK);
    assert(bell_scheduler_refresh_profile() == ESP_OK);
    start();
    m24_selection(2, 2, 0);
    advance(1000);
    assert(ring_count == 1);
    m24_edit("GET_PROFILE_SCHEDULE", id, "", M24_OK, "\"end_time\":\"09:05:00\"");
}

static void m24_relay_on_boundaries_and_duplicates(void)
{
    fixture(8, 58, 58);
    int id = m24_add(1, "2026-12-15", "09:00:00", "2026-12-15", "09:01:00", true);
    add_weekly(21, 2, 2, "08:59", 60000, true);
    add_weekly(22, 2, 2, "08:59", 2000, true); // Pending old-profile ring.
    add_weekly(23, 2, 2, "09:00", 5000, true);
    add_dates(24, 1, "09:00", 3000, "[\"2026-12-15\"]");
    add_weekly(25, 2, 2, "09:01", 4000, true);
    start();
    expect("{\"cmd\":\"TEST_BELL\",\"duration\":3000}", M24_OK, "Manual LED test started");
    advance(4000);
    assert(ring_count == 2 && rings[1].duration == 60000 && bell_output_is_ringing());
    int64_t old_off_time = output_off_us;
    advance(58000);
    m24_selection(2, 1, id);
    assert(simulated_us < old_off_time && !bell_output_is_ringing());
    advance(4000);
    assert(ring_count == 3 && rings[2].duration == 3000 && !bell_output_is_ringing());
    expect("{\"cmd\":\"SYNC_RTC\",\"datetime\":\"2026-12-15T08:59:59\"}", M24_OK, "RTC synchronized");
    advance(2000);
    assert(ring_count == 3);
    advance(59000);
    m24_selection(2, 2, 0);
    assert(ring_count == 4 && rings[3].duration == 4000);
    m24_remove(id);
}

static void m24_midminute_holiday_and_vacation(void)
{
    fixture(8, 59, 58);
    set_clock(2026, 12, 15, 8, 59, 58);
    int id = m24_add(1, "2026-12-15", "09:00:05", "2026-12-15", "09:01:00", true);
    add_weekly(31, 1, 2, "09:00", 2000, true);
    add_weekly(32, 1, 2, "09:01", 2000, true);
    start();
    advance(7000);
    m24_selection(2, 1, id);
    assert(ring_count == 0);
    expect(add_blocking_holiday, M24_OK, "saved to flash");
    m24_edit("UPDATE_PROFILE_SCHEDULE", id, ",\"end_time\":\"09:02:00\"", M24_OK, "period updated");
    advance(55000);
    assert(ring_count == 0);
    expect("{\"cmd\":\"TEST_BELL\",\"duration\":1000}", M24_OK, "Manual LED test started");
    m24_remove(id);
    assert(ring_count == 1 && bell_output_is_ringing());
    fixture(8, 59, 58);
    id = m24_add(1, "2026-12-15", "09:00:00", "2026-12-15", "09:02:00", true);
    add_dates(33, 1, "09:00", 2000, "[\"2026-12-15\"]");
    expect("{\"cmd\":\"ADD_HOLIDAY\",\"id\":4,\"name\":\"Bench vacation\",\"type\":\"VACATION\","
           "\"start_date\":\"2026-12-15\",\"end_date\":\"2026-12-15\"}", M24_OK, "saved to flash");
    start();
    advance(2000);
    m24_selection(2, 1, id);
    assert(ring_count == 0);
    m24_remove(id);
}

static int concurrent_period;

static void m24_disable_during_read(void)
{
    m24_edit("ENABLE_PROFILE_SCHEDULE", concurrent_period, ",\"enabled\":false", M24_OK, "period disabled");
}

static void m24_edit_overlaps_rtc_poll(void)
{
    fixture(8, 59, 58);
    concurrent_period = m24_add(1, "2026-12-15", "09:00:00", "2026-12-15", "09:30:00", true);
    add_weekly(34, 1, 2, "09:00", 2000, true);
    start();
    advance(1950);
    during_rtc_read = m24_disable_during_read;
    advance(1050);
    assert(during_rtc_read == NULL && ring_count == 0);
    m24_selection(2, 2, 0);
}

static void m24_sync_during_manual_select(void)
{
    expect("{\"cmd\":\"SYNC_RTC\",\"datetime\":\"2026-12-15T09:00:00\"}", M24_OK, "RTC synchronized");
}

static void m24_manual_select_cannot_use_stale_rtc_sample(void)
{
    fixture(8, 59, 58);
    int id = m24_add(1, "2026-12-15", "09:00:00", "2026-12-15", "09:30:00", true);
    unsigned writes = mock_nvs_profile_writes;
    start();
    during_rtc_read = m24_sync_during_manual_select;
    expect("{\"cmd\":\"SET_ACTIVE_PROFILE\",\"id\":1}", M24_ERROR, "Scheduler unavailable");
    advance(50);
    assert(during_rtc_read == NULL && mock_nvs_profile_writes == writes && ring_count == 0);
    m24_selection(2, 1, id);
}

static void m24_disabled_profile_remains_ineligible(void)
{
    fixture(8, 59, 58);
    expect("{\"cmd\":\"ADD_PROFILE\",\"id\":3,\"name\":\"Disabled target\",\"enabled\":false}", M24_OK, "saved to flash");
    int id = m24_add(3, "2026-12-15", "09:00:00", "2026-12-15", "09:02:00", true);
    add_weekly(35, 3, 2, "09:00", 2000, true);
    start();
    expect(M24_STATUS, M24_OK, "\"next_activation\":null,\"count\":1,\"enabled_count\":1");
    advance(2000);
    m24_selection(2, 2, 0);
    assert(ring_count == 0);
    expect("{\"cmd\":\"SET_DEFAULT_PROFILE\",\"profile_id\":3}", M24_ERROR, "Disabled profile cannot be activated");
    expect("{\"cmd\":\"UPDATE_PROFILE\",\"id\":3,\"enabled\":true}", M24_OK, "saved to flash");
    m24_selection(2, 3, id);
    advance(1000);
    assert(ring_count == 0);
}

static void m24_capacity_id_and_page_roundtrip(void)
{
    fixture(8, 30, 0);
    for (int i = 1; i <= 32; ++i) {
        assert(m24_add(1, "2026-12-15", "09:00:00", "2026-12-15", "09:01:00", false) == i);
    }
    expect(M24_ADD "}", M24_ERROR, "Maximum profile activation records reached");
    assert(strlen(mock_nvs_profile_sched) < 2080);
    cJSON *page = m24_reply("{\"cmd\":\"GET_PROFILE_SCHEDULES\"}");
    assert(m24_number(page, "count") == 16 && m24_number(page, "total") == 32 && m24_number(page, "next_after_id") == 16);
    const cJSON *items = cJSON_GetObjectItemCaseSensitive(page, "schedules");
    assert(cJSON_GetArraySize(items) == 16 && m24_number(cJSON_GetArrayItem(items, 15), "id") == 16);
    cJSON_Delete(page);
    expect("{\"cmd\":\"GET_PROFILE_SCHEDULES\",\"after_id\":16}", M24_OK, "\"count\":16,\"total\":32,\"next_after_id\":null");
    m24_remove(8);
    assert(bell_profile_scheduler_load() == ESP_OK);
    assert(m24_add(1, "2026-12-15", "09:00:00", "2026-12-15", "09:01:00", false) == 33);
    m24_edit("GET_PROFILE_SCHEDULE", 8, "", M24_ERROR, "not found");
    m24_edit("GET_PROFILE_SCHEDULE", 9, "", M24_OK, "\"schedule\":{\"id\":9,");
}

static void m24_lowered_limit_preserves_stored_periods(void)
{
    fixture(8, 59, 58);
    mock_nvs_profile_sched = "[1,2,[[1,1,20261215,32400,20261215,32460,true],[2,2,20261215,32460,20261215,32520,true]]]";
    assert(bell_profile_scheduler_load() == ESP_OK);
    start();
    advance(2000);
    m24_selection(2, 1, 1);
    expect("{\"cmd\":\"GET_PROFILE_SCHEDULES\"}", M24_OK, "\"count\":2,\"total\":2");
    expect(M24_ADD "}", M24_ERROR, "Maximum profile activation records reached");
    m24_remove(1);
    expect(M24_ADD "}", M24_ERROR, "Maximum profile activation records reached");
    m24_remove(2);
    expect(M24_ADD "}", M24_OK, "\"id\":3");
}

static void m24_exhausted_high_water(void)
{
    mock_nvs_profile_sched = "[1,2147483647,[[2147483647,1,20261215,0,20261216,0,false]]]";
    assert(bell_profile_scheduler_load() == ESP_OK);
    m24_remove(2147483647);
    assert(strcmp(mock_nvs_profile_sched, "[1,2147483647,[]]") == 0);
    assert(bell_profile_scheduler_load() == ESP_OK);
    expect(M24_ADD "}", M24_ERROR, "IDs exhausted");
}

static void m24_definite_and_uncertain_flash_failures(void)
{
    fixture(8, 59, 58);
    int id = m24_add(1, "2026-12-15", "08:00:00", "2026-12-15", "09:05:00", true);
    add_weekly(20, 1, 2, "09:00", 30000, true);
    start();
    advance(2000);
    assert(ring_count == 1 && bell_output_is_ringing());
    unsigned writes = mock_nvs_profile_sched_writes;
    char saved[224];
    assert(strlen(mock_nvs_profile_sched) < sizeof(saved));
    strcpy(saved, mock_nvs_profile_sched);
    mock_nvs_available_entries = 0;
    m24_edit("DELETE_PROFILE_SCHEDULE", id, "", M24_ERROR, "Not enough NVS space");
    assert(mock_nvs_profile_sched_writes == writes);
    m24_selection(2, 1, id);
    mock_nvs_available_entries = 504;
    mock_nvs_write_error = ESP_ERR_NVS_NOT_ENOUGH_SPACE;
    m24_edit("DELETE_PROFILE_SCHEDULE", id, "", M24_ERROR, "Not enough NVS space");
    assert(strcmp(mock_nvs_profile_sched, saved) == 0 && bell_output_is_ringing());
    mock_nvs_write_error = ESP_OK;
    mock_nvs_commit_error = ESP_FAIL;
    m24_edit("DELETE_PROFILE_SCHEDULE", id, "", M24_ERROR, "Unable to save");
    mock_nvs_commit_error = ESP_OK;
    assert(!bell_output_is_ringing() && strcmp(mock_nvs_profile_sched, saved) == 0);
    expect(M24_STATUS, M24_ERROR, "storage unavailable");
    m24_edit("DELETE_PROFILE_SCHEDULE", id, "", M24_ERROR, "storage unavailable");
    expect("{\"cmd\":\"TEST_BELL\",\"duration\":1000}", M24_OK, "Manual LED test started");
}

static void m24_reject_corrupt_storage(void)
{
    fixture(8, 59, 58);
    add_weekly(71, 2, 2, "09:00", 2000, true);
    const char *legacy = mock_nvs_profiles;
    mock_nvs_profile_sched = "[1,1,[[1,1,20261215,0,20261216,0,true],[1,1,20261216,0,20261217,0,true]]]";
    assert(bell_profile_scheduler_load() == ESP_ERR_INVALID_RESPONSE);
    start();
    advance(3000);
    assert(ring_count == 0 && mock_nvs_profiles == legacy && mock_nvs_profile_sched_writes == 0);
    expect(M24_ADD "}", M24_ERROR, "storage unavailable");
    expect("{\"cmd\":\"GET_DEFAULT_PROFILE\"}", M24_OK, "\"profile_id\":2");
    expect("{\"cmd\":\"DELETE_PROFILE\",\"id\":2}", M24_ERROR, "Unable to verify profile activation references");
    expect("{\"cmd\":\"GET_SCHEDULES\"}", M24_OK, "\"count\":1");
}

static void m24_reject_indexed_read_fault(void)
{
    mock_nvs_profile_sched = "[1,0,[]]";
    mock_nvs_profile_sched_read_error = ESP_ERR_NVS_NOT_FOUND;
    assert(bell_profile_scheduler_load() == ESP_ERR_INVALID_RESPONSE);
    expect(M24_STATUS, M24_ERROR, "storage unavailable");
    assert(mock_nvs_profile_sched_writes == 0);
}

static int run_profile_scheduler_cases(const char *name)
{
    if (strcmp(name, "corruption") == 0) {
        RUN_CASE(m24_reject_corrupt_storage);
        return 0;
    }
    if (strcmp(name, "indexed-corruption") == 0) {
        RUN_CASE(m24_reject_indexed_read_fault);
        return 0;
    }
    assert(bell_profile_scheduler_load() == ESP_OK);
    if (strcmp(name, "periods") == 0) {
        RUN_CASE(m24_fallback_and_legacy_list);
        RUN_CASE(m24_future_and_exact_adjacent_boundaries);
        RUN_CASE(m24_overlap_disable_and_enable);
        RUN_CASE(m24_edit_live_activation_and_fallback);
        RUN_CASE(m24_validate_requests_and_references);
        RUN_CASE(m24_legacy_schedule_scope_and_ble);
    } else if (strcmp(name, "clock") == 0) {
        RUN_CASE(m24_leap_day_month_and_year);
        RUN_CASE(m24_rtc_adjustments_restart_and_invalid_time);
    } else if (strcmp(name, "ring") == 0) {
        RUN_CASE(m24_relay_on_boundaries_and_duplicates);
        RUN_CASE(m24_midminute_holiday_and_vacation);
        RUN_CASE(m24_edit_overlaps_rtc_poll);
        RUN_CASE(m24_manual_select_cannot_use_stale_rtc_sample);
    } else if (strcmp(name, "eligibility") == 0) {
        RUN_CASE(m24_disabled_profile_remains_ineligible);
    } else if (strcmp(name, "capacity") == 0) {
        RUN_CASE(m24_capacity_id_and_page_roundtrip);
    } else if (strcmp(name, "reduced-limit") == 0) {
        RUN_CASE(m24_lowered_limit_preserves_stored_periods);
    } else if (strcmp(name, "storage") == 0) {
        RUN_CASE(m24_definite_and_uncertain_flash_failures);
    } else if (strcmp(name, "exhausted") == 0) {
        RUN_CASE(m24_exhausted_high_water);
    } else {
        assert(strcmp(name, "legacy") == 0);
        RUN_CASE(test_profile_switch);
        RUN_CASE(test_profile_switch_overlapping_rtc_read);
        RUN_CASE(test_uncertain_profile_commit_blocks_auto);
    }
    return 0;
}
