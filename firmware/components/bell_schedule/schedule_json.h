#pragma once

#include "bell_schedule.h"

/** Apply the same V1.8 field rules for requests and stored records. */
const char *schedule_apply_fields(const cJSON *fields, bell_schedule_t *item, bool creating);
