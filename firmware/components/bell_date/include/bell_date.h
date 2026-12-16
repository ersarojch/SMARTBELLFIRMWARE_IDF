#pragma once

#include <stdbool.h>
#include <stdint.h>

enum { BELL_DATE_TEXT_CAPACITY = 11 };

/** Validate a local Gregorian YYYYMMDD date in the DS3231 2000–2099 range. */
bool bell_date_key_valid(uint32_t key);
bool bell_date_parse(const char *text, uint32_t *key);

/** Format a previously validated key as YYYY-MM-DD. */
void bell_date_format(uint32_t key, char text[BELL_DATE_TEXT_CAPACITY]);
