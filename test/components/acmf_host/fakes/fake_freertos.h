#ifndef ACMF_HOST_FAKE_FREERTOS_H
#define ACMF_HOST_FAKE_FREERTOS_H

#include <stdbool.h>
#include <stddef.h>

#include "FreeRTOS.h"

typedef enum {
    FAKE_FREERTOS_CREATE_MUTEX = 0,
    FAKE_FREERTOS_CREATE_BINARY_SEMAPHORE,
    FAKE_FREERTOS_CREATE_COUNTING_SEMAPHORE,
    FAKE_FREERTOS_CREATE_STATIC_STREAM,
    FAKE_FREERTOS_CREATE_TASK,
    FAKE_FREERTOS_CREATE_COUNT,
} fake_freertos_create_type_t;

void fake_freertos_reset(void);
size_t fake_freertos_reap_finished_tasks(void);
void fake_freertos_force_cleanup(void);
void fake_freertos_fail_create(fake_freertos_create_type_t type,
                                size_t nth_attempt);
size_t fake_freertos_create_attempts(fake_freertos_create_type_t type);
size_t fake_freertos_release_abandoned_static_streams(void);
bool fake_freertos_task_finished(TaskHandle_t task);
bool fake_freertos_task_is_registered(TaskHandle_t task);
bool fake_freertos_task_delete_requested(TaskHandle_t task);
bool fake_freertos_no_active_tasks(void *ctx);
bool fake_freertos_no_live_tasks(void *ctx);
size_t fake_freertos_fallback_issue_count(void);

#endif
