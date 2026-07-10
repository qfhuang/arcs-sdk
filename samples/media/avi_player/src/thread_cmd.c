/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "FreeRTOS.h"
#include "task.h"

#include "shell.h"

#define THREAD_DEFAULT_SAMPLE_MS 1000U
#define THREAD_MIN_SAMPLE_MS     100U
#define THREAD_MAX_SAMPLE_MS     60000U
#define THREAD_TASK_SLOP         4U

typedef struct {
    const char *name;
    UBaseType_t number;
    UBaseType_t priority;
    configSTACK_DEPTH_TYPE stack_free;
    eTaskState state;
    uint64_t runtime_delta;
    uint32_t cpu_x100;
} thread_row_t;

static const char *thread_state_name(eTaskState state)
{
    switch (state) {
    case eRunning:
        return "RUN";
    case eReady:
        return "RDY";
    case eBlocked:
        return "BLK";
    case eSuspended:
        return "SUS";
    case eDeleted:
        return "DEL";
    default:
        return "INV";
    }
}

static uint32_t runtime_delta(configRUN_TIME_COUNTER_TYPE after,
                              configRUN_TIME_COUNTER_TYPE before)
{
    return (uint32_t)((configRUN_TIME_COUNTER_TYPE)(after - before));
}

static const TaskStatus_t *find_task_status(const TaskStatus_t *tasks,
                                            UBaseType_t task_count,
                                            const TaskStatus_t *target)
{
    for (UBaseType_t i = 0; i < task_count; i++) {
        if (tasks[i].xTaskNumber == target->xTaskNumber) {
            return &tasks[i];
        }
    }

    return NULL;
}

static UBaseType_t capture_task_state(TaskStatus_t **tasks_out,
                                      configRUN_TIME_COUNTER_TYPE *total_out)
{
#if (configUSE_TRACE_FACILITY == 1)
    UBaseType_t capacity = uxTaskGetNumberOfTasks() + THREAD_TASK_SLOP;

    for (int retry = 0; retry < 3; retry++) {
        TaskStatus_t *tasks = pvPortMalloc(capacity * sizeof(TaskStatus_t));
        if (tasks == NULL) {
            return 0;
        }

        UBaseType_t actual = uxTaskGetSystemState(tasks, capacity, total_out);
        if (actual > 0) {
            *tasks_out = tasks;
            return actual;
        }

        vPortFree(tasks);
        capacity = uxTaskGetNumberOfTasks() + THREAD_TASK_SLOP;
    }
#else
    (void)tasks_out;
    (void)total_out;
#endif

    return 0;
}

static void sort_rows_by_cpu(thread_row_t *rows, UBaseType_t row_count)
{
    for (UBaseType_t i = 1; i < row_count; i++) {
        thread_row_t key = rows[i];
        UBaseType_t j = i;

        while ((j > 0) && (rows[j - 1].runtime_delta < key.runtime_delta)) {
            rows[j] = rows[j - 1];
            j--;
        }
        rows[j] = key;
    }
}

static int parse_sample_ms(int argc, char *argv[], uint32_t *sample_ms)
{
    *sample_ms = THREAD_DEFAULT_SAMPLE_MS;

    if (argc < 2) {
        return 0;
    }

    if (strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "--help") == 0) {
        return 1;
    }

    char *end = NULL;
    unsigned long value = strtoul(argv[1], &end, 10);
    if (end == argv[1] || *end != '\0' ||
        value < THREAD_MIN_SAMPLE_MS || value > THREAD_MAX_SAMPLE_MS) {
        return -EINVAL;
    }

    *sample_ms = (uint32_t)value;
    return 0;
}

static int cmd_thread(int argc, char *argv[])
{
    Shell *shell = shellGetCurrent();
    uint32_t sample_ms;
    int ret = parse_sample_ms(argc, argv, &sample_ms);

    if (ret == 1) {
        shellPrint(shell, "Usage: thread [sample_ms]\r\n");
        shellPrint(shell, "  sample_ms range: %u-%u, default: %u\r\n",
                   THREAD_MIN_SAMPLE_MS, THREAD_MAX_SAMPLE_MS,
                   THREAD_DEFAULT_SAMPLE_MS);
        return 0;
    }
    if (ret != 0) {
        shellPrint(shell, "Usage: thread [sample_ms]\r\n");
        shellPrint(shell, "Error: sample_ms must be %u-%u\r\n",
                   THREAD_MIN_SAMPLE_MS, THREAD_MAX_SAMPLE_MS);
        return ret;
    }

#if ((configUSE_TRACE_FACILITY == 1) && (configGENERATE_RUN_TIME_STATS == 1))
    TaskStatus_t *before = NULL;
    TaskStatus_t *after = NULL;
    configRUN_TIME_COUNTER_TYPE total_before = 0;
    configRUN_TIME_COUNTER_TYPE total_after = 0;

    UBaseType_t before_count = capture_task_state(&before, &total_before);
    if (before_count == 0 || before == NULL) {
        shellPrint(shell, "Error: failed to capture task state before sample\r\n");
        return -ENOMEM;
    }

    vTaskDelay(pdMS_TO_TICKS(sample_ms));

    UBaseType_t after_count = capture_task_state(&after, &total_after);
    if (after_count == 0 || after == NULL) {
        vPortFree(before);
        shellPrint(shell, "Error: failed to capture task state after sample\r\n");
        return -ENOMEM;
    }

    uint64_t total_delta = runtime_delta(total_after, total_before);
    if (total_delta == 0) {
        total_delta = 1;
    }

    thread_row_t *rows = pvPortMalloc(after_count * sizeof(thread_row_t));
    if (rows == NULL) {
        vPortFree(after);
        vPortFree(before);
        shellPrint(shell, "Error: failed to allocate thread rows\r\n");
        return -ENOMEM;
    }

    uint64_t idle_delta = 0;
    TaskHandle_t idle_handle = xTaskGetIdleTaskHandle();

    for (UBaseType_t i = 0; i < after_count; i++) {
        const TaskStatus_t *prev = find_task_status(before, before_count, &after[i]);
        configRUN_TIME_COUNTER_TYPE previous_runtime =
            prev ? prev->ulRunTimeCounter : (configRUN_TIME_COUNTER_TYPE)0;
        uint64_t delta = runtime_delta(after[i].ulRunTimeCounter, previous_runtime);

        rows[i].name = after[i].pcTaskName ? after[i].pcTaskName : "?";
        rows[i].number = after[i].xTaskNumber;
        rows[i].priority = after[i].uxCurrentPriority;
        rows[i].stack_free = after[i].usStackHighWaterMark;
        rows[i].state = after[i].eCurrentState;
        rows[i].runtime_delta = delta;
        rows[i].cpu_x100 = (uint32_t)((delta * 10000ULL) / total_delta);

        if (after[i].xHandle == idle_handle) {
            idle_delta = delta;
        }
    }

    sort_rows_by_cpu(rows, after_count);

    uint32_t idle_x100 = (uint32_t)((idle_delta * 10000ULL) / total_delta);
    uint32_t load_x100 = (idle_x100 >= 10000U) ? 0U : (10000U - idle_x100);

    shellPrint(shell, "CPU load: %lu.%02lu%%, idle: %lu.%02lu%%, sample: %lu ms\r\n",
               (unsigned long)(load_x100 / 100U),
               (unsigned long)(load_x100 % 100U),
               (unsigned long)(idle_x100 / 100U),
               (unsigned long)(idle_x100 % 100U),
               (unsigned long)sample_ms);
    shellPrint(shell, "%-6s %-10s %-4s %-8s %-5s %-5s %s\r\n",
               "CPU%", "RUN", "PRI", "STKFREE", "STATE", "ID", "NAME");
    shellPrint(shell, "------------------------------------------------\r\n");

    for (UBaseType_t i = 0; i < after_count; i++) {
        shellPrint(shell, "%3lu.%02lu %-10lu %-4lu %-8lu %-5s %-5lu %s\r\n",
                   (unsigned long)(rows[i].cpu_x100 / 100U),
                   (unsigned long)(rows[i].cpu_x100 % 100U),
                   (unsigned long)rows[i].runtime_delta,
                   (unsigned long)rows[i].priority,
                   (unsigned long)rows[i].stack_free,
                   thread_state_name(rows[i].state),
                   (unsigned long)rows[i].number,
                   rows[i].name);
    }

    vPortFree(rows);
    vPortFree(after);
    vPortFree(before);
    return 0;
#else
    shellPrint(shell,
               "Error: FreeRTOS runtime stats are disabled "
               "(configUSE_TRACE_FACILITY=%d, configGENERATE_RUN_TIME_STATS=%d)\r\n",
               configUSE_TRACE_FACILITY, configGENERATE_RUN_TIME_STATS);
    return -ENOTSUP;
#endif
}

SHELL_EXPORT_CMD(SHELL_CMD_PERMISSION(0) | SHELL_CMD_TYPE(SHELL_TYPE_CMD_MAIN) |
                     SHELL_CMD_DISABLE_RETURN,
                 thread, cmd_thread, show task cpu usage);
