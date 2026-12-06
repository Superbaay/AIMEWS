#pragma once
#include "freertos/FreeRTOS.h"
typedef void *TaskHandle_t;
typedef void (*TaskFunction_t)(void *);
void vTaskDelay(TickType_t ticks);
void vTaskDelayUntil(TickType_t *prev, TickType_t inc);
TickType_t xTaskGetTickCount(void);
BaseType_t xTaskCreatePinnedToCore(TaskFunction_t fn, const char *name, uint32_t stack, void *arg,
                                   UBaseType_t prio, TaskHandle_t *h, BaseType_t core);
void vTaskDelete(TaskHandle_t t);
uint32_t ulTaskNotifyTake(BaseType_t clear, TickType_t timeout);
void vTaskNotifyGiveFromISR(TaskHandle_t t, BaseType_t *woken);
TaskHandle_t xTaskGetCurrentTaskHandle(void);
UBaseType_t uxTaskPriorityGet(TaskHandle_t t);
BaseType_t xPortGetCoreID(void);
