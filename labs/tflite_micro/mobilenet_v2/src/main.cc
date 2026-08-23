#define LOG_TAG "tflm_mobilenet_v2"
extern "C" {
#include "FreeRTOS.h"
#include <lisa_log.h>
#include "task.h"
extern volatile uint32_t SystemCoreClock;
}
#include <cstdint>
#include <cstring>
#include "sysutils.h"
#include "luna_platform.h"
#include "tensorflow/lite/micro/micro_interpreter.h"
#include "tensorflow/lite/micro/micro_mutable_op_resolver.h"
#include "tensorflow/lite/schema/schema_generated.h"
#include "tensorflow/lite/micro/kernels/luna/add.h"
#include "tensorflow/lite/micro/kernels/luna/conv2d.h"
#include "tensorflow/lite/micro/kernels/luna/conv2d_int8.h"
#include "tensorflow/lite/micro/kernels/luna/depthwise_conv2d.h"
#include "tensorflow/lite/micro/kernels/luna/depthwise_conv2d_int8.h"
#include "tensorflow/lite/micro/kernels/luna/fully_connected.h"
#include "tensorflow/lite/micro/kernels/luna/fully_connected_int8.h"
#include "tensorflow/lite/micro/kernels/luna/maximum_minimum.h"
#include "tensorflow/lite/micro/kernels/luna/pooling.h"
#include "tensorflow/lite/micro/kernels/micro_ops.h"
extern const unsigned char g_mobilenet_v2_model[];
extern const unsigned int g_mobilenet_v2_model_len;
namespace
{
constexpr size_t kArenaBytes = CONFIG_TFLM_MOBILENET_V2_TENSOR_ARENA_SIZE;
__psram_noinit__ __attribute__((aligned(16))) uint8_t tensor_arena[kArenaBytes];
__attribute__((section(".fast.data"), aligned(16))) StackType_t inference_stack[1024];
StaticTask_t inference_tcb;
tflite::luna::LunaKernelProfileStats profile_stats;
tflite::luna::LunaKernelProfileBreakdown profile_breakdown;
tflite::luna::LunaKernelInternalProfile internal_profile;

void LogKernelBreakdown(const char *name)
{
    LOGI("profile %s outer: eval=%d total=%llu input=%d/%llu filter=%d/%llu", name, profile_stats.eval_count,
         static_cast<unsigned long long>(profile_stats.total_cycles), profile_breakdown.input_copy.eval_count,
         static_cast<unsigned long long>(profile_breakdown.input_copy.total_cycles),
         profile_breakdown.filter_copy.eval_count,
         static_cast<unsigned long long>(profile_breakdown.filter_copy.total_cycles));
    LOGI("profile %s outer: bias=%d/%llu call=%d/%llu output=%d/%llu", name,
         profile_breakdown.bias_copy.eval_count,
         static_cast<unsigned long long>(profile_breakdown.bias_copy.total_cycles),
         profile_breakdown.luna_call.eval_count,
         static_cast<unsigned long long>(profile_breakdown.luna_call.total_cycles),
         profile_breakdown.output_copy.eval_count,
         static_cast<unsigned long long>(profile_breakdown.output_copy.total_cycles));
}

void LogInternalProfile(const char *name)
{
    LOGI("profile %s inner: input=%d/%llu filter=%d/%llu clear=%d/%llu", name,
         internal_profile.input_transform.eval_count,
         static_cast<unsigned long long>(internal_profile.input_transform.total_cycles),
         internal_profile.filter_transform.eval_count,
         static_cast<unsigned long long>(internal_profile.filter_transform.total_cycles),
         internal_profile.scratch_clear.eval_count,
         static_cast<unsigned long long>(internal_profile.scratch_clear.total_cycles));
    LOGI("profile %s inner: config=%d/%llu pack=%d/%llu para=%d/%llu", name,
         internal_profile.command_config.eval_count,
         static_cast<unsigned long long>(internal_profile.command_config.total_cycles), internal_profile.weight_pack.eval_count,
         static_cast<unsigned long long>(internal_profile.weight_pack.total_cycles), internal_profile.para_pack.eval_count,
         static_cast<unsigned long long>(internal_profile.para_pack.total_cycles));
    LOGI("profile %s inner: hw=%d/%llu output=%d/%llu active=%d/%llu", name,
         internal_profile.hardware_call.eval_count,
         static_cast<unsigned long long>(internal_profile.hardware_call.total_cycles),
         internal_profile.output_transform.eval_count,
         static_cast<unsigned long long>(internal_profile.output_transform.total_cycles), internal_profile.activation.eval_count,
         static_cast<unsigned long long>(internal_profile.activation.total_cycles));
}

void LogLunaProfiles()
{
    profile_stats = tflite::luna::Conv2DInt8LunaProfile();
    profile_breakdown = tflite::luna::Conv2DInt8LunaBreakdown();
    LogKernelBreakdown("conv");
    internal_profile = tflite::luna::Conv2DInt8InternalProfile();
    LogInternalProfile("conv");

    profile_stats = tflite::luna::DepthwiseConv2DInt8LunaProfile();
    profile_breakdown = tflite::luna::DepthwiseConv2DInt8LunaBreakdown();
    LogKernelBreakdown("depthwise");
    internal_profile = tflite::luna::DepthwiseConv2DInt8InternalProfile();
    LogInternalProfile("depthwise");

    profile_stats = tflite::luna::FullyConnectedInt8LunaProfile();
    profile_breakdown = tflite::luna::FullyConnectedInt8LunaBreakdown();
    LogKernelBreakdown("fc");
    internal_profile = tflite::luna::FullyConnectedInt8InternalProfile();
    LogInternalProfile("fc");

    profile_stats = tflite::luna::AddInt8LunaProfile();
    LOGI("profile add luna: eval=%d cycles=%llu", profile_stats.eval_count,
         static_cast<unsigned long long>(profile_stats.total_cycles));
    profile_stats = tflite::luna::AddInt8QuantizedProfile();
    LOGI("profile add quantized: eval=%d cycles=%llu", profile_stats.eval_count,
         static_cast<unsigned long long>(profile_stats.total_cycles));
    profile_stats = tflite::luna::AddInt8FallbackProfile();
    LOGI("profile add fallback: eval=%d cycles=%llu", profile_stats.eval_count,
         static_cast<unsigned long long>(profile_stats.total_cycles));

    profile_stats = tflite::luna::MinimumInt8FusedProfile();
    LOGI("profile minimum fused: eval=%d cycles=%llu", profile_stats.eval_count,
         static_cast<unsigned long long>(profile_stats.total_cycles));
    profile_stats = tflite::luna::MinimumInt8QuantizedProfile();
    LOGI("profile minimum quantized: eval=%d cycles=%llu", profile_stats.eval_count,
         static_cast<unsigned long long>(profile_stats.total_cycles));
    profile_stats = tflite::luna::MinimumInt8FallbackProfile();
    LOGI("profile minimum fallback: eval=%d cycles=%llu", profile_stats.eval_count,
         static_cast<unsigned long long>(profile_stats.total_cycles));
}

int RunInference()
{
    luna_platform_init();
    LOGI("Luna clock: %u Hz", luna_platform_clock_hz());
    const tflite::Model *model = tflite::GetModel(g_mobilenet_v2_model);
    if (model == nullptr || model->version() != TFLITE_SCHEMA_VERSION) {
        return -1;
    }
    LOGI("mobilenet_v2 inference started");
    tflite::MicroMutableOpResolver<10> resolver;
    if (resolver.AddConv2D(tflite::luna::Register_CONV_2D_INT8()) != kTfLiteOk ||
        resolver.AddDepthwiseConv2D(tflite::luna::Register_DEPTHWISE_CONV_2D_INT8()) != kTfLiteOk ||
        resolver.AddFullyConnected(tflite::luna::Register_FULLY_CONNECTED_INT8()) != kTfLiteOk ||
        resolver.AddAdd(tflite::luna::Register_ADD_INT8()) != kTfLiteOk || resolver.AddMean() != kTfLiteOk ||
        resolver.AddMinimum(tflite::luna::Register_MINIMUM_INT8()) != kTfLiteOk ||
        resolver.AddMul(tflite::Register_MUL()) != kTfLiteOk || resolver.AddPad(tflite::Register_PAD()) != kTfLiteOk ||
        resolver.AddQuantize() != kTfLiteOk || resolver.AddSub() != kTfLiteOk) {
        return -2;
    }
    tflite::MicroInterpreter interpreter(model, resolver, tensor_arena, kArenaBytes);
    if (interpreter.AllocateTensors() != kTfLiteOk) {
        return -3;
    }
    LOGI("tensor arena: used=%u capacity=%u", static_cast<unsigned>(interpreter.arena_used_bytes()),
         static_cast<unsigned>(kArenaBytes));
    TfLiteTensor *input = interpreter.input(0);
    if (input == nullptr || input->type != kTfLiteUInt8) {
        return -4;
    }
    std::memset(input->data.uint8, 128, input->bytes);
    const uint32_t core_clock_hz = SystemCoreClock;
    const uint64_t invoke_start = __get_rv_cycle();
    if (interpreter.Invoke() != kTfLiteOk) {
        return -5;
    }
    const uint64_t invoke_cycles = __get_rv_cycle() - invoke_start;
    const uint64_t invoke_time_us = core_clock_hz == 0u
                                        ? 0u
                                        : invoke_cycles * 1000000u / static_cast<uint64_t>(core_clock_hz);
    LOGI("mobilenet_v2 inference time: %llu us (%llu cycles at %u Hz)",
         static_cast<unsigned long long>(invoke_time_us), static_cast<unsigned long long>(invoke_cycles),
         core_clock_hz);
    const TfLiteTensor *output = interpreter.output(0);
    if (output == nullptr) {
        return -6;
    }
    uint32_t checksum = 0;
    int top1 = 0;
    for (size_t i = 0; i < output->bytes; ++i) {
        checksum += output->data.uint8[i];
        if (output->data.uint8[i] > output->data.uint8[top1]) {
            top1 = static_cast<int>(i);
        }
    }
    LOGI("mobilenet_v2 passed: output=%u checksum=%u top1=%d invoke=%llu cycles conv_luna=%d depthwise_luna=%d "
         "fc_luna=%d",
         output->bytes, checksum, top1, static_cast<unsigned long long>(invoke_cycles),
         tflite::luna::Conv2DInt8LunaEvalCount(), tflite::luna::DepthwiseConv2DInt8LunaEvalCount(),
         tflite::luna::FullyConnectedInt8LunaEvalCount());
    LogLunaProfiles();
    return 0;
}
void InferenceTask(void *)
{
    const int result = RunInference();
    LOGI("mobilenet_v2 result=%d stack_free=%u", result,
         static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr) * sizeof(StackType_t)));
    vTaskDelete(nullptr);
}
} // namespace
int main(int, char **)
{
    if (xTaskCreateStatic(InferenceTask, "mobilenet_v2", 1024, nullptr, configMAX_PRIORITIES - 2, inference_stack,
                          &inference_tcb) == nullptr) {
        LOGE("failed to create mobilenet_v2 task");
        return -1;
    }
    return 0;
}
