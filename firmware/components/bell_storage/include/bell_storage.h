#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

typedef enum {
    BELL_STORAGE_OPEN,
    BELL_STORAGE_WRITE,
    BELL_STORAGE_COMMIT,
} bell_storage_stage_t;

/** Initialize the default NVS partition. Errors are returned without erase-and-retry. */
esp_err_t bell_storage_init(void);

/** Read one NVS string into caller-owned storage. Capacity includes the terminating NUL. */
esp_err_t bell_storage_read_string(const char *name_space, const char *key, char *value, size_t capacity);

/** Check for a key of any NVS type without creating a namespace or reading its value. */
esp_err_t bell_storage_key_exists(const char *name_space, const char *key, bool *exists);

/** Preflight capacity for an NVS string, including its terminating NUL. A write can still fail. */
esp_err_t bell_storage_check_string_capacity(size_t bytes);

/** Replace one string and commit it. The optional stage reports where a failure occurred. */
esp_err_t bell_storage_write_string(const char *name_space, const char *key, const char *value,
                                    bell_storage_stage_t *stage);

/** Read typed Preferences values. Existing unreadable keys return an error distinct from absence. */
esp_err_t bell_storage_read_u32(const char *name_space, const char *key, uint32_t *value);
esp_err_t bell_storage_read_u8(const char *name_space, const char *key, uint8_t *value);
esp_err_t bell_storage_write_u32(const char *name_space, const char *key, uint32_t value,
                                 bell_storage_stage_t *stage);
esp_err_t bell_storage_write_u8(const char *name_space, const char *key, uint8_t value);
/** Remove one key and commit. Returns NVS_NOT_FOUND for an absent key. */
esp_err_t bell_storage_erase_key(const char *name_space, const char *key);
