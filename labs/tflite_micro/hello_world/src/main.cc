/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "tflm_hello_world"
extern "C" {
#include "FreeRTOS.h"
#include <lisa_log.h>
#include "task.h"
}

#include <cmath>
#include <cstdint>

#include "luna_platform.h"
#include "model_data.h"
#include "tensorflow/lite/micro/kernels/luna/fully_connected.h"
#include "tensorflow/lite/micro/micro_interpreter.h"
#include "tensorflow/lite/micro/micro_mutable_op_resolver.h"
#include "tensorflow/lite/schema/schema_generated.h"

namespace
{

constexpr int kTensorArenaSize = 4 * 1024;
constexpr UBaseType_t kInferenceTaskStackDepth = 2048;

alignas(16) uint8_t tensor_arena[kTensorArenaSize];
__attribute__((section(".fast.data"), aligned(16)))
StackType_t inference_task_stack[kInferenceTaskStackDepth];
StaticTask_t inference_task_tcb;

using HelloWorldOpResolver = tflite::MicroMutableOpResolver<1>;

bool RunInference(tflite::MicroInterpreter &interpreter, int8_t input_value, float input_float)
{
    TfLiteTensor *input = interpreter.input(0);
    TfLiteTensor *output = interpreter.output(0);
    if (input == nullptr || output == nullptr || input->type != kTfLiteInt8 || output->type != kTfLiteInt8) {
        LOGE("invalid model input/output tensors");
        return false;
    }

    input->data.int8[0] = input_value;
    if (interpreter.Invoke() != kTfLiteOk) {
        LOGE("Invoke() failed for input=%d", input_value);
        return false;
    }

    const float result = (output->data.int8[0] - output->params.zero_point) * output->params.scale;
    const float expected = std::sin(input_float);
    const float error = std::fabs(result - expected);
    LOGI("input=%.2f output=%.4f expected=%.4f error=%.4f", input_float, result, expected, error);
    return error <= 0.05f;
}

int RunHelloWorld()
{
    LOGI("TFLM int8 hello world start");

    if (g_hello_world_int8_model_data_len == 0) {
        LOGE("model data is empty");
        return -1;
    }

    const tflite::Model *model = tflite::GetModel(g_hello_world_int8_model_data);
    if (model == nullptr || model->version() != TFLITE_SCHEMA_VERSION) {
        LOGE("unsupported model schema: model=%d runtime=%d", model == nullptr ? -1 : model->version(),
             TFLITE_SCHEMA_VERSION);
        return -1;
    }

    HelloWorldOpResolver resolver;
    if (resolver.AddFullyConnected(tflite::luna::Register_FULLY_CONNECTED_INT8()) != kTfLiteOk) {
        LOGE("failed to register Luna FULLY_CONNECTED operator");
        return -1;
    }

    luna_platform_init();
    tflite::luna::ResetFullyConnectedInt8KernelStats();

    tflite::MicroInterpreter interpreter(model, resolver, tensor_arena, sizeof(tensor_arena));
    if (interpreter.AllocateTensors() != kTfLiteOk) {
        LOGE("AllocateTensors() failed, arena=%u bytes", static_cast<unsigned>(sizeof(tensor_arena)));
        return -1;
    }

    constexpr int8_t kInputs[] = {-96, -63, -34, 0};
    constexpr float kInputFloats[] = {0.77f, 1.57f, 2.30f, 3.14f};
    for (unsigned int i = 0; i < sizeof(kInputs) / sizeof(kInputs[0]); ++i) {
        if (!RunInference(interpreter, kInputs[i], kInputFloats[i])) {
            LOGE("inference result check failed at case %u", i);
            return -1;
        }
    }

    const int luna_evals = tflite::luna::FullyConnectedInt8LunaEvalCount();
    const int fallback_evals = tflite::luna::FullyConnectedInt8FallbackEvalCount();
    if (luna_evals <= 0 || fallback_evals != 0) {
        LOGE("Luna operator was not fully used: luna_evals=%d fallback_evals=%d", luna_evals, fallback_evals);
        return -1;
    }

    LOGI("TFLM int8 hello world passed: luna_evals=%d fallback_evals=%d", luna_evals, fallback_evals);
    return 0;
}

bool IsInSram(const volatile void *pointer)
{
    const uintptr_t address = reinterpret_cast<uintptr_t>(pointer);
    constexpr uintptr_t kSramBegin = CONFIG_MEM_SRAM_BASE;
    constexpr uintptr_t kSramEnd = kSramBegin + CONFIG_MEM_SRAM_SIZE;
    return address >= kSramBegin && address < kSramEnd;
}

void InferenceTask(void *argument)
{
    (void)argument;

    volatile uint8_t stack_marker = 0;
    if (!IsInSram(&stack_marker)) {
        LOGE("inference task stack is outside SRAM: %p", &stack_marker);
        vTaskDelete(nullptr);
        return;
    }

    (void)RunHelloWorld();

    const UBaseType_t free_words = uxTaskGetStackHighWaterMark(nullptr);
    const unsigned int used_bytes = static_cast<unsigned int>(
        (kInferenceTaskStackDepth - free_words) * sizeof(StackType_t));
    const unsigned int free_bytes =
        static_cast<unsigned int>(free_words * sizeof(StackType_t));
    LOGI("inference task SRAM stack: used=%u bytes free=%u bytes", used_bytes,
         free_bytes);
    vTaskDelete(nullptr);
}

} // namespace

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    TaskHandle_t inference_task = xTaskCreateStatic(
        InferenceTask, "tflm_luna", kInferenceTaskStackDepth, nullptr,
        configMAX_PRIORITIES - 2, inference_task_stack, &inference_task_tcb);
    if (inference_task == nullptr) {
        LOGE("failed to create SRAM inference task");
        return -1;
    }

    return 0;
}
