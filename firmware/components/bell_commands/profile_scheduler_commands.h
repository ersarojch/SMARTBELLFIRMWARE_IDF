#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "cJSON.h"

typedef struct {
    const char *message;
    cJSON *fields;
    int32_t id;
    bool success;
} profile_scheduler_reply_t;

bool handle_profile_scheduler_command(const char *command, const cJSON *request, profile_scheduler_reply_t *reply);
