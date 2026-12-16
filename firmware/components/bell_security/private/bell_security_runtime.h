#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

typedef struct {
    int64_t level_since_ms;
    bool pressed;
    bool debounced_pressed;
    bool armed;
} bell_security_button_t;

/** Initialize with the sampled level and armed=false so a hold that spans reboot only fires once. */
bool bell_security_sample_button(bell_security_button_t *button, bool pressed, int64_t now_ms);
esp_err_t bell_security_stage_recovery(int64_t now_ms);
bool bell_security_restart_due(int64_t now_ms);
