#ifndef VINTF_HOST_TASK_H
#define VINTF_HOST_TASK_H

#include "../../../fakes/include/task.h"

void xTaskNotifyGive(TaskHandle_t task);
void vTaskNotifyGiveFromISR(TaskHandle_t task, BaseType_t *higher_priority);
uint32_t ulTaskNotifyTake(BaseType_t clear_on_exit, TickType_t ticks_to_wait);

#define portYIELD_FROM_ISR(value) ((void)(value))

#endif
