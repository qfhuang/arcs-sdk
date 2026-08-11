#ifndef BT_AUDIO_SEEK_FAKE_TASK_H
#define BT_AUDIO_SEEK_FAKE_TASK_H

#include "FreeRTOS.h"

BaseType_t xTaskCreate(TaskFunction_t entry, const char *name,
                       uint32_t stack_depth, void *arg,
                       UBaseType_t priority, TaskHandle_t *created_task);
void vTaskDelete(TaskHandle_t task);
void vTaskDelay(TickType_t ticks);
TickType_t xTaskGetTickCount(void);
void xTaskNotifyGive(TaskHandle_t task);
void vTaskNotifyGiveFromISR(TaskHandle_t task, BaseType_t *yield);
uint32_t ulTaskNotifyTake(BaseType_t clear_on_exit, TickType_t wait_ticks);

#endif
