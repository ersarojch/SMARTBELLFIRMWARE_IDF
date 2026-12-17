#include "bell_nvs_host_mock.h"

#include <assert.h>
#include <string.h>

#include "nvs_flash.h"

const char *mock_nvs_profiles;
char mock_nvs_list[4000];
bool mock_nvs_list_exists;
const char *mock_nvs_holidays;
const char *mock_nvs_profile_sched;
size_t mock_nvs_available_entries = 504;
unsigned mock_nvs_profile_sched_writes;
unsigned mock_nvs_writes;
unsigned mock_nvs_commits;
unsigned mock_nvs_profile_writes;
unsigned mock_nvs_profile_commits;
unsigned mock_nvs_holiday_writes;
unsigned mock_nvs_holiday_commits;
esp_err_t mock_nvs_init_error;
esp_err_t mock_nvs_read_error;
esp_err_t mock_nvs_profile_read_error;
esp_err_t mock_nvs_holiday_read_error;
esp_err_t mock_nvs_profile_sched_read_error;
esp_err_t mock_nvs_open_write_error;
esp_err_t mock_nvs_write_error;
esp_err_t mock_nvs_commit_error;
mock_nvs_scalar_t mock_nvs_pairpin = {.type = NVS_TYPE_ANY};
mock_nvs_scalar_t mock_nvs_pending = {.type = NVS_TYPE_ANY};
mock_nvs_scalar_t mock_nvs_needchg = {.type = NVS_TYPE_ANY};
mock_nvs_scalar_t mock_nvs_setup_used = {.type = NVS_TYPE_ANY};
unsigned mock_nvs_security_commits;
unsigned mock_nvs_security_fail_commit_at;

static char staged[sizeof(mock_nvs_list)];
static char stored_profiles[sizeof(mock_nvs_list)];
static char stored_holidays[sizeof(mock_nvs_list)];
static char stored_profile_sched[sizeof(mock_nvs_list)];
static bool staged_write;
static enum { LIST, PROFILES, HOLIDAYS, PROFILE_SCHED } staged_key;
static mock_nvs_scalar_t staged_scalar;
static mock_nvs_scalar_t *scalar_target;
static bool open;
static bool security;
static nvs_open_mode_t open_mode;

esp_err_t nvs_flash_init(void)
{
    return mock_nvs_init_error;
}

esp_err_t nvs_get_stats(const char *partition, nvs_stats_t *stats)
{
    assert(partition == NULL);
    *stats = (nvs_stats_t){.available_entries = mock_nvs_available_entries};
    return ESP_OK;
}

esp_err_t nvs_open(const char *name_space, nvs_open_mode_t mode, nvs_handle_t *handle)
{
    assert(!open);
    security = strcmp(name_space, "bellsec") == 0;
    assert(security || strcmp(name_space, "smartbell") == 0);
    bool absent = security ? mock_nvs_pairpin.type == NVS_TYPE_ANY && mock_nvs_pending.type == NVS_TYPE_ANY &&
                             mock_nvs_needchg.type == NVS_TYPE_ANY &&
                             mock_nvs_setup_used.type == NVS_TYPE_ANY
                           : !mock_nvs_list_exists && mock_nvs_holidays == NULL && mock_nvs_profiles == NULL &&
                             mock_nvs_read_error == ESP_OK && mock_nvs_profile_read_error == ESP_OK &&
                             mock_nvs_holiday_read_error == ESP_OK && mock_nvs_profile_sched == NULL &&
                             mock_nvs_profile_sched_read_error == ESP_OK;
    if (mode == NVS_READONLY && absent) {
        return ESP_ERR_NVS_NOT_FOUND;
    }
    if (mode == NVS_READWRITE && mock_nvs_open_write_error != ESP_OK) {
        return mock_nvs_open_write_error;
    }
    open = true;
    open_mode = mode;
    *handle = 1;
    return ESP_OK;
}

esp_err_t nvs_get_str(nvs_handle_t handle, const char *key, char *value, size_t *length)
{
    assert(open && !security && handle == 1 && open_mode == NVS_READONLY);
    const char *text;
    if (strcmp(key, "list") == 0) {
        if (mock_nvs_read_error != ESP_OK) {
            return mock_nvs_read_error;
        }
        text = mock_nvs_list_exists ? mock_nvs_list : NULL;
    } else if (strcmp(key, "profiles") == 0) {
        if (mock_nvs_profile_read_error != ESP_OK) {
            return mock_nvs_profile_read_error;
        }
        text = mock_nvs_profiles;
    } else if (strcmp(key, "profile_sched") == 0) {
        if (mock_nvs_profile_sched_read_error != ESP_OK) {
            return mock_nvs_profile_sched_read_error;
        }
        text = mock_nvs_profile_sched;
    } else {
        assert(strcmp(key, "holidays") == 0);
        if (mock_nvs_holiday_read_error != ESP_OK) {
            return mock_nvs_holiday_read_error;
        }
        text = mock_nvs_holidays;
    }
    if (text == NULL) {
        return ESP_ERR_NVS_NOT_FOUND;
    }
    size_t required = strlen(text) + 1;
    if (*length < required) {
        return ESP_ERR_NVS_INVALID_LENGTH;
    }
    memcpy(value, text, required);
    *length = required;
    return ESP_OK;
}

static mock_nvs_scalar_t *security_key(const char *key)
{
    if (strcmp(key, "pairpin") == 0) {
        return &mock_nvs_pairpin;
    }
    if (strcmp(key, "pending") == 0) {
        return &mock_nvs_pending;
    }
    if (strcmp(key, "setup_used") == 0) {
        return &mock_nvs_setup_used;
    }
    assert(strcmp(key, "needchg") == 0);
    return &mock_nvs_needchg;
}

esp_err_t nvs_find_key(nvs_handle_t handle, const char *key, nvs_type_t *type)
{
    assert(open && handle == 1 && open_mode == NVS_READONLY);
    if (security) {
        const mock_nvs_scalar_t *scalar = security_key(key);
        if (type != NULL) {
            *type = scalar->type;
        }
        return scalar->type == NVS_TYPE_ANY ? ESP_ERR_NVS_NOT_FOUND : ESP_OK;
    }
    bool exists;
    if (strcmp(key, "list") == 0) {
        exists = mock_nvs_list_exists;
    } else if (strcmp(key, "profiles") == 0) {
        exists = mock_nvs_profiles != NULL;
    } else if (strcmp(key, "profile_sched") == 0) {
        exists = mock_nvs_profile_sched != NULL;
    } else {
        assert(strcmp(key, "holidays") == 0);
        exists = mock_nvs_holidays != NULL;
    }
    if (type != NULL) {
        *type = NVS_TYPE_STR;
    }
    return exists ? ESP_OK : ESP_ERR_NVS_NOT_FOUND;
}

static esp_err_t get_scalar(nvs_handle_t handle, const char *key, nvs_type_t type, uint32_t *value)
{
    assert(security);
    nvs_type_t found_type;
    esp_err_t error = nvs_find_key(handle, key, &found_type);
    if (error != ESP_OK) {
        return error;
    }
    if (found_type != type) {
        return ESP_ERR_NVS_TYPE_MISMATCH;
    }
    *value = security_key(key)->value;
    return ESP_OK;
}

esp_err_t nvs_get_u32(nvs_handle_t handle, const char *key, uint32_t *value)
{
    return get_scalar(handle, key, NVS_TYPE_U32, value);
}

esp_err_t nvs_get_u8(nvs_handle_t handle, const char *key, uint8_t *value)
{
    uint32_t storage;
    esp_err_t error = get_scalar(handle, key, NVS_TYPE_U8, &storage);
    if (error == ESP_OK) {
        *value = (uint8_t)storage;
    }
    return error;
}

static esp_err_t set_scalar(nvs_handle_t handle, const char *key, nvs_type_t type, uint32_t value)
{
    assert(open && security && handle == 1 && open_mode == NVS_READWRITE && !staged_write);
    if (mock_nvs_write_error != ESP_OK) {
        return mock_nvs_write_error;
    }
    staged_scalar = (mock_nvs_scalar_t){.type = type, .value = value};
    scalar_target = security_key(key);
    staged_write = true;
    return ESP_OK;
}

esp_err_t nvs_set_u32(nvs_handle_t handle, const char *key, uint32_t value)
{
    return set_scalar(handle, key, NVS_TYPE_U32, value);
}

esp_err_t nvs_set_u8(nvs_handle_t handle, const char *key, uint8_t value)
{
    return set_scalar(handle, key, NVS_TYPE_U8, value);
}

esp_err_t nvs_erase_key(nvs_handle_t handle, const char *key)
{
    assert(security && strcmp(key, "pending") == 0);
    if (security_key(key)->type == NVS_TYPE_ANY) {
        return ESP_ERR_NVS_NOT_FOUND;
    }
    return set_scalar(handle, key, NVS_TYPE_ANY, 0);
}

esp_err_t nvs_set_str(nvs_handle_t handle, const char *key, const char *value)
{
    assert(open && !security && handle == 1 && open_mode == NVS_READWRITE && !staged_write);
    if (strcmp(key, "profiles") == 0) {
        staged_key = PROFILES;
        ++mock_nvs_profile_writes;
    } else if (strcmp(key, "holidays") == 0) {
        staged_key = HOLIDAYS;
        ++mock_nvs_holiday_writes;
    } else if (strcmp(key, "profile_sched") == 0) {
        staged_key = PROFILE_SCHED;
        ++mock_nvs_profile_sched_writes;
    } else {
        assert(strcmp(key, "list") == 0);
        staged_key = LIST;
        ++mock_nvs_writes;
    }
    if (mock_nvs_write_error != ESP_OK) {
        return mock_nvs_write_error;
    }
    assert(strlen(value) < sizeof(staged));
    strcpy(staged, value);
    staged_write = true;
    return ESP_OK;
}

esp_err_t nvs_commit(nvs_handle_t handle)
{
    assert(open && handle == 1 && staged_write);
    if (security) {
        ++mock_nvs_security_commits;
        if (mock_nvs_security_commits == mock_nvs_security_fail_commit_at) {
            return ESP_ERR_NVS_INVALID_STATE;
        }
        if (mock_nvs_commit_error == ESP_OK) {
            *scalar_target = staged_scalar;
        }
        return mock_nvs_commit_error;
    }
    if (staged_key == PROFILES) {
        ++mock_nvs_profile_commits;
    } else if (staged_key == HOLIDAYS) {
        ++mock_nvs_holiday_commits;
    } else if (staged_key == LIST) {
        ++mock_nvs_commits;
    }
    if (mock_nvs_commit_error != ESP_OK) {
        return mock_nvs_commit_error;
    }
    if (staged_key == PROFILES) {
        strcpy(stored_profiles, staged);
        mock_nvs_profiles = stored_profiles;
    } else if (staged_key == HOLIDAYS) {
        strcpy(stored_holidays, staged);
        mock_nvs_holidays = stored_holidays;
    } else if (staged_key == PROFILE_SCHED) {
        strcpy(stored_profile_sched, staged);
        mock_nvs_profile_sched = stored_profile_sched;
    } else {
        strcpy(mock_nvs_list, staged);
        mock_nvs_list_exists = true;
    }
    return ESP_OK;
}

void nvs_close(nvs_handle_t handle)
{
    assert(open && handle == 1);
    open = false;
    staged_write = false;
}

