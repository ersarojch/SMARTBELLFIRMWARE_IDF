#include "bell_storage.h"

#include <pthread.h>
#include <stdbool.h>

#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *const TAG = "STORAGE";
static pthread_mutex_t storage_mutex = PTHREAD_MUTEX_INITIALIZER;
static bool initialized;

esp_err_t bell_storage_init(void)
{
    if (pthread_mutex_lock(&storage_mutex) != 0) {
        return ESP_FAIL;
    }
    esp_err_t error = ESP_OK;
    if (!initialized) {
        error = nvs_flash_init();
        if (error == ESP_OK) {
            initialized = true;
            ESP_LOGI(TAG, "NVS initialized");
        } else {
            ESP_LOGE(TAG, "NVS initialization failed: %s", esp_err_to_name(error));
        }
    }
    pthread_mutex_unlock(&storage_mutex);
    return error;
}

esp_err_t bell_storage_read_string(const char *name_space, const char *key, char *value, size_t capacity)
{
    if (name_space == NULL || key == NULL || value == NULL || capacity == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (pthread_mutex_lock(&storage_mutex) != 0) {
        return ESP_FAIL;
    }
    nvs_handle_t handle;
    esp_err_t error = initialized ? nvs_open(name_space, NVS_READONLY, &handle) : ESP_ERR_NVS_NOT_INITIALIZED;
    if (error == ESP_OK) {
        size_t length = capacity;
        error = nvs_get_str(handle, key, value, &length);
        nvs_close(handle);
    }
    pthread_mutex_unlock(&storage_mutex);
    if (error != ESP_OK && error != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGE(TAG, "Read failed for %s/%s: %s", name_space, key, esp_err_to_name(error));
    }
    return error;
}

esp_err_t bell_storage_key_exists(const char *name_space, const char *key, bool *exists)
{
    if (name_space == NULL || key == NULL || exists == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (pthread_mutex_lock(&storage_mutex) != 0) {
        return ESP_FAIL;
    }
    nvs_handle_t handle;
    esp_err_t error = initialized ? nvs_open(name_space, NVS_READONLY, &handle) : ESP_ERR_NVS_NOT_INITIALIZED;
    if (error == ESP_OK) {
        error = nvs_find_key(handle, key, NULL);
        nvs_close(handle);
    }
    pthread_mutex_unlock(&storage_mutex);
    if (error == ESP_OK || error == ESP_ERR_NVS_NOT_FOUND) {
        *exists = error == ESP_OK;
        return ESP_OK;
    }
    return error;
}

esp_err_t bell_storage_write_string(const char *name_space, const char *key, const char *value,
                                    bell_storage_stage_t *stage)
{
    bell_storage_stage_t step = BELL_STORAGE_OPEN;
    if (stage != NULL) {
        *stage = step;
    }
    if (name_space == NULL || key == NULL || value == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (pthread_mutex_lock(&storage_mutex) != 0) {
        return ESP_FAIL;
    }

    nvs_handle_t handle;
    esp_err_t error = initialized ? nvs_open(name_space, NVS_READWRITE, &handle) : ESP_ERR_NVS_NOT_INITIALIZED;
    if (error == ESP_OK) {
        step = BELL_STORAGE_WRITE;
        error = nvs_set_str(handle, key, value);
        if (error == ESP_OK) {
            step = BELL_STORAGE_COMMIT;
            error = nvs_commit(handle);
        }
        nvs_close(handle);
    }
    pthread_mutex_unlock(&storage_mutex);

    if (stage != NULL) {
        *stage = step;
    }
    if (error == ESP_OK) {
        ESP_LOGI(TAG, "Data committed for %s/%s", name_space, key);
    } else {
        static const char *const steps[] = {"Open", "Write", "Commit"};
        ESP_LOGE(TAG, "%s failed for %s/%s: %s", steps[step], name_space, key, esp_err_to_name(error));
    }
    return error;
}

esp_err_t bell_storage_check_string_capacity(size_t bytes)
{
    if (bytes == 0 || bytes > 4000) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (pthread_mutex_lock(&storage_mutex) != 0) {
        return ESP_FAIL;
    }
    nvs_stats_t stats;
    esp_err_t error = initialized ? nvs_get_stats(NULL, &stats) : ESP_ERR_NVS_NOT_INITIALIZED;
    pthread_mutex_unlock(&storage_mutex);
    if (error == ESP_OK && stats.available_entries < 1 + (bytes + 31) / 32) {
        return ESP_ERR_NVS_NOT_ENOUGH_SPACE;
    }
    return error;
}

static esp_err_t read_number(const char *name_space, const char *key, nvs_type_t type, void *value)
{
    if (name_space == NULL || key == NULL || value == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (pthread_mutex_lock(&storage_mutex) != 0) {
        return ESP_FAIL;
    }
    nvs_handle_t handle;
    esp_err_t error = initialized ? nvs_open(name_space, NVS_READONLY, &handle) : ESP_ERR_NVS_NOT_INITIALIZED;
    if (error == ESP_OK) {
        nvs_type_t stored_type;
        error = nvs_find_key(handle, key, &stored_type);
        if (error == ESP_OK) {
            if (stored_type != type) {
                error = ESP_ERR_NVS_TYPE_MISMATCH;
            } else {
                error = type == NVS_TYPE_U32 ? nvs_get_u32(handle, key, value) : nvs_get_u8(handle, key, value);
                if (error == ESP_ERR_NVS_NOT_FOUND) {
                    error = ESP_ERR_INVALID_RESPONSE;
                }
            }
        }
        nvs_close(handle);
    }
    pthread_mutex_unlock(&storage_mutex);
    return error;
}

static esp_err_t write_number(const char *name_space, const char *key, nvs_type_t type, uint32_t value,
                              bell_storage_stage_t *stage)
{
    bell_storage_stage_t step = BELL_STORAGE_OPEN;
    if (stage != NULL) {
        *stage = step;
    }
    if (name_space == NULL || key == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (pthread_mutex_lock(&storage_mutex) != 0) {
        return ESP_FAIL;
    }
    nvs_handle_t handle;
    esp_err_t error = initialized ? nvs_open(name_space, NVS_READWRITE, &handle) : ESP_ERR_NVS_NOT_INITIALIZED;
    if (error == ESP_OK) {
        step = BELL_STORAGE_WRITE;
        error = type == NVS_TYPE_U32 ? nvs_set_u32(handle, key, value) : nvs_set_u8(handle, key, (uint8_t)value);
        if (error == ESP_OK) {
            step = BELL_STORAGE_COMMIT;
            error = nvs_commit(handle);
        }
        nvs_close(handle);
    }
    pthread_mutex_unlock(&storage_mutex);
    if (stage != NULL) {
        *stage = step;
    }
    return error;
}

esp_err_t bell_storage_read_u32(const char *name_space, const char *key, uint32_t *value)
{
    return read_number(name_space, key, NVS_TYPE_U32, value);
}

esp_err_t bell_storage_read_u8(const char *name_space, const char *key, uint8_t *value)
{
    return read_number(name_space, key, NVS_TYPE_U8, value);
}

esp_err_t bell_storage_write_u32(const char *name_space, const char *key, uint32_t value,
                                 bell_storage_stage_t *stage)
{
    return write_number(name_space, key, NVS_TYPE_U32, value, stage);
}

esp_err_t bell_storage_write_u8(const char *name_space, const char *key, uint8_t value)
{
    return write_number(name_space, key, NVS_TYPE_U8, value, NULL);
}

esp_err_t bell_storage_erase_key(const char *name_space, const char *key)
{
    if (name_space == NULL || key == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (pthread_mutex_lock(&storage_mutex) != 0) {
        return ESP_FAIL;
    }
    nvs_handle_t handle;
    esp_err_t error = initialized ? nvs_open(name_space, NVS_READWRITE, &handle) : ESP_ERR_NVS_NOT_INITIALIZED;
    if (error == ESP_OK) {
        error = nvs_erase_key(handle, key);
        if (error == ESP_OK) {
            error = nvs_commit(handle);
        }
        nvs_close(handle);
    }
    pthread_mutex_unlock(&storage_mutex);
    return error;
}
