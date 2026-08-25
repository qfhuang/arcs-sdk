/*
 * Copyright (c) 2026 Anhui Listenai Co., Ltd.
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "thinker_snoring"

#include <lisa_log.h>
#include <stdint.h>

#include "FreeRTOS.h"
#include "task.h"

#include "snoring_net.h"

#define SNORING_TASK_STACK_WORDS (4096U)

__attribute__((section(".fast.data"), aligned(4))) static StackType_t s_snoring_task_stack[SNORING_TASK_STACK_WORDS];
static StaticTask_t s_snoring_task_tcb;

static void snoring_inference_task(void *argument)
{
    (void)argument;

    const int8_t *input_data = (const int8_t *)(uintptr_t)CONFIG_THINKER_SNORING_NET_INPUT_ADDR;
    const char *label = NULL;
    int8_t score = 0;

    LOGI("snoring test input: flash=0x%08x size=%u", CONFIG_THINKER_SNORING_NET_INPUT_ADDR,
         CONFIG_THINKER_SNORING_NET_INPUT_SIZE);

    if (snoring_net_init() != 0) {
        LOGE("snoring net init failed");
        vTaskDelete(NULL);
        return;
    }

    if (snoring_net_process(input_data, CONFIG_THINKER_SNORING_NET_INPUT_SIZE, &label, &score) != 0) {
        LOGE("snoring net process failed");
        (void)snoring_net_deinit();
        vTaskDelete(NULL);
        return;
    }

    LOGI("snoring result: label=%s score=%d", label, score);
    (void)snoring_net_deinit();
    vTaskDelete(NULL);
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    TaskHandle_t task = xTaskCreateStatic(snoring_inference_task, "snoring_ap", SNORING_TASK_STACK_WORDS, NULL,
                                          configMAX_PRIORITIES - 2, s_snoring_task_stack, &s_snoring_task_tcb);
    if (task == NULL) {
        LOGE("create snoring task failed");
        return -1;
    }

    return 0;
}
