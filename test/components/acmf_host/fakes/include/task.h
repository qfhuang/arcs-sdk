#ifndef ACMF_HOST_TASK_H
#define ACMF_HOST_TASK_H

#include "FreeRTOS.h"

BaseType_t xTaskCreate(TaskFunction_t entry, const char *name,
                       uint32_t stack_depth, void *arg,
                       UBaseType_t priority, TaskHandle_t *created_task);
void vTaskDelete(TaskHandle_t task);
void vTaskDelay(TickType_t ticks);
TickType_t xTaskGetTickCount(void);
void fake_task_yield(void);

#define taskYIELD() fake_task_yield()

#endif
