#pragma once

#include "freertos/FreeRTOS.h"

TaskHandle_t xTaskCreateStatic(void (*entry)(void *), const char *name, uint32_t stack_bytes, void *arg,
                               UBaseType_t priority, StackType_t *stack, StaticTask_t *buffer);
TickType_t xTaskGetTickCount(void);
BaseType_t xTaskDelayUntil(TickType_t *last_wake, TickType_t increment);
void vTaskDelay(TickType_t ticks);
void vTaskDelayUntil(TickType_t *last_wake, TickType_t increment);
uint32_t ulTaskNotifyTake(BaseType_t clear, TickType_t ticks);
void xTaskNotifyGive(TaskHandle_t task);
UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t task);
