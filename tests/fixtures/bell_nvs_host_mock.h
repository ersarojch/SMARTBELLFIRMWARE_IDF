#pragma once

#include "nvs.h"

extern const char *mock_nvs_profiles;
extern char mock_nvs_list[4000];
extern bool mock_nvs_list_exists;
extern const char *mock_nvs_holidays;
extern const char *mock_nvs_profile_sched;
extern size_t mock_nvs_available_entries;
extern unsigned mock_nvs_profile_sched_writes;
extern unsigned mock_nvs_writes;
extern unsigned mock_nvs_commits;
extern unsigned mock_nvs_profile_writes;
extern unsigned mock_nvs_profile_commits;
extern unsigned mock_nvs_holiday_writes;
extern unsigned mock_nvs_holiday_commits;
extern esp_err_t mock_nvs_init_error;
extern esp_err_t mock_nvs_read_error;
extern esp_err_t mock_nvs_profile_read_error;
extern esp_err_t mock_nvs_holiday_read_error;
extern esp_err_t mock_nvs_profile_sched_read_error;
extern esp_err_t mock_nvs_open_write_error;
extern esp_err_t mock_nvs_write_error;
extern esp_err_t mock_nvs_commit_error;

typedef struct {
    nvs_type_t type;
    uint32_t value;
} mock_nvs_scalar_t;

extern mock_nvs_scalar_t mock_nvs_pairpin;
extern mock_nvs_scalar_t mock_nvs_pending;
extern mock_nvs_scalar_t mock_nvs_needchg;
// Obsolete storage record used to exercise rollback compatibility.
extern mock_nvs_scalar_t mock_nvs_setup_used;
extern unsigned mock_nvs_security_commits;
extern unsigned mock_nvs_security_fail_commit_at;
