#pragma once

#include "bell_holidays.h"

const char *holiday_apply_fields(const cJSON *object, bell_holiday_t *holiday, bool adding);
