#pragma once

#include <stdint.h>

typedef uint32_t TickType_t;
typedef uint32_t StackType_t;
typedef unsigned UBaseType_t;
typedef int BaseType_t;
typedef struct { int placeholder; } StaticTask_t;
typedef StaticTask_t *TaskHandle_t;

#define pdTRUE 1
#define pdFALSE 0
#define pdMS_TO_TICKS(ms) ((ms) / 10U)
#define portMAX_DELAY UINT32_MAX
