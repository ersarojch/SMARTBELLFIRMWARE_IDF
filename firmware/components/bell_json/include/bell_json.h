#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "cJSON.h"

/** Parse a single complete JSON value. The caller deletes the result with cJSON_Delete(). */
cJSON *bell_json_parse(const char *text, size_t length);

/** Match the Arduino integer type: decimal or exponent tokens are excluded. */
bool bell_json_is_int(const cJSON *value);

/** Find a case-sensitive object member. An omitted key yields NULL, a duplicate yields false. */
bool bell_json_find_field(const cJSON *object, const char *key, const cJSON **value);
