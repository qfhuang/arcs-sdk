/*
 * Copyright (c) 2026 Anhui Listenai Co., Ltd.
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "thinker_translation"

#include <lisa_log.h>
#include <stdint.h>

#include "FreeRTOS.h"
#include "task.h"

#include "offline_translation.h"

#define TRANSLATION_RESULT_SIZE (256U)

__attribute__((section(".fast.data"), aligned(4))) static StackType_t s_translation_task_stack[4096];
static StaticTask_t s_translation_task_tcb;
static char s_translation_result[TRANSLATION_RESULT_SIZE];
static const char s_translation_sentence[] = "May the Force be with you.";

static void translation_task(void *argument)
{
    (void)argument;

    LOGI("translation input: %s", s_translation_sentence);
    if (offline_translation_init() != 0) {
        LOGE("offline translation init failed");
        vTaskDelete(NULL);
        return;
    }

    if (offline_translation_translate(s_translation_sentence, s_translation_result,
                                      sizeof(s_translation_result)) != 0) {
        LOGE("offline translation inference failed");
        (void)offline_translation_deinit();
        vTaskDelete(NULL);
        return;
    }

    LOGI("translation result: %s", s_translation_result);
    (void)offline_translation_deinit();
    vTaskDelete(NULL);
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    TaskHandle_t task = xTaskCreateStatic(translation_task, "translation_ap",
                                          sizeof(s_translation_task_stack) / sizeof(s_translation_task_stack[0]), NULL,
                                          configMAX_PRIORITIES - 2, s_translation_task_stack, &s_translation_task_tcb);
    if (task == NULL) {
        LOGE("create translation task failed");
        return -1;
    }

    return 0;
}
