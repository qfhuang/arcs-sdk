#define LOG_TAG "thinker_resnet18"
#include <lisa_log.h>

#include <stdint.h>

#include "FreeRTOS.h"
#include "task.h"

#include "resnet18.h"
#include "test_image_apple.h"

/* 推理任务栈需要放到快速内存中，确保推理速度 */
__attribute__((section(".fast.data"), aligned(4))) static StackType_t s_inference_task_stack[4096];
static StaticTask_t s_inference_task_tcb;

static void resnet18_inference_task(void *arg)
{
    (void)arg;

    const char *label = NULL;
    int8_t score = 0;

    if (resnet18_init() != 0) {
        LOGE("resnet18 init failed");
        vTaskDelete(NULL);
        return;
    }

    if (resnet18_process(test_image, TEST_IMAGE_WIDTH, TEST_IMAGE_HEIGHT, false, &label, &score) != 0) {
        LOGE("resnet18 process failed");
        (void)resnet18_deinit();
        vTaskDelete(NULL);
        return;
    }

    LOGI("resnet18 result: label=%s score=%d", label, score);

    (void)resnet18_deinit();
    vTaskDelete(NULL);
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    TaskHandle_t inference_task_handle = xTaskCreateStatic(
        resnet18_inference_task, "resnet18_ap", sizeof(s_inference_task_stack) / sizeof(s_inference_task_stack[0]),
        NULL, configMAX_PRIORITIES - 2, s_inference_task_stack, &s_inference_task_tcb);
    if (inference_task_handle == NULL) {
        LOGE("create inference_task failed");
        return -1;
    }

    return 0;
}
