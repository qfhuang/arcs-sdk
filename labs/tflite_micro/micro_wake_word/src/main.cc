/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "tflm_micro_wake_word"
extern "C" {
#include "FreeRTOS.h"
#include "frontend.h"
#include "frontend_util.h"
#include "lisa_audio.h"
#include "lisa_device.h"
#include <lisa_log.h>
#include "task.h"
}

#include <cstdint>
#include <cstring>
#include <new>

#include "luna_platform.h"
#include "sysutils.h"
#include "tensorflow/lite/micro/kernels/luna/conv2d.h"
#include "tensorflow/lite/micro/kernels/luna/depthwise_conv2d.h"
#include "tensorflow/lite/micro/kernels/luna/fully_connected.h"
#include "tensorflow/lite/micro/kernels/micro_ops.h"
#include "tensorflow/lite/micro/micro_allocator.h"
#include "tensorflow/lite/micro/micro_interpreter.h"
#include "tensorflow/lite/micro/micro_mutable_op_resolver.h"
#include "tensorflow/lite/micro/micro_resource_variable.h"

extern const unsigned char g_micro_wake_word_model[];
extern const unsigned int g_micro_wake_word_model_len;

namespace {

constexpr size_t kArenaBytes = 512u * 1024u;
constexpr size_t kPcmRingSamples = 128u * 1024u;
constexpr size_t kPcmScratchSamples = 1024u;
constexpr size_t kFeatureSize = 40u;
constexpr size_t kModelStride = 3u;
constexpr float kProbabilityCutoff = 0.9f;
constexpr float kProbabilityReleaseCutoff = 0.3f;
constexpr size_t kSlidingWindowSize = 5u;
constexpr size_t kDetectionCooldownSlices = 74u;
constexpr size_t kReleaseInferenceCount = 3u;
static_assert((kPcmRingSamples & (kPcmRingSamples - 1u)) == 0u,
              "PCM ring size must be a power of two");

using WakeWordOpResolver = tflite::MicroMutableOpResolver<20>;

struct WakeWordContext {
    WakeWordOpResolver resolver;
    tflite::MicroAllocator *allocator;
    tflite::MicroResourceVariables *variables;
    tflite::MicroInterpreter *interpreter;
    FrontendState frontend;
    lisa_device_t *audio;
    TaskHandle_t controller_task;
    TaskHandle_t inference_task;
    volatile bool accepting_audio;
    volatile bool stop_requested;
    volatile bool inference_exited;
    bool frontend_initialized;
    bool callback_registered;
    bool recording_started;
    volatile uint32_t ring_write;
    volatile uint32_t ring_read;
    volatile uint32_t captured_samples;
    volatile uint32_t dropped_samples;
    volatile uint32_t max_pending_samples;
    uint32_t processed_samples;
    uint32_t feature_frames;
    uint32_t inference_count;
    uint32_t invoke_failures;
    uint32_t detections;
    uint32_t inference_stack_free;
    uint8_t feature_stride;
    int8_t feature_window[kModelStride * kFeatureSize];
    float recent_probabilities[kSlidingWindowSize];
    size_t probability_index;
    size_t cooldown_slices_remaining;
    size_t release_inference_count;
    bool detection_armed;
};

__psram_noinit__ __attribute__((aligned(kArenaBytes))) uint8_t tensor_arena[kArenaBytes];
__psram_noinit__ __attribute__((aligned(32))) int16_t pcm_ring[kPcmRingSamples];
__psram_noinit__ __attribute__((aligned(32))) int16_t pcm_scratch[kPcmScratchSamples];

__attribute__((section(".fast.data"), aligned(16))) StackType_t controller_stack[1024];
__attribute__((section(".fast.data"), aligned(16))) StackType_t inference_stack[2048];
StaticTask_t controller_tcb;
StaticTask_t inference_tcb;

WakeWordContext context;
alignas(tflite::MicroInterpreter) uint8_t interpreter_storage[sizeof(tflite::MicroInterpreter)];

uint32_t PcmPending(const WakeWordContext &ctx)
{
    __sync_synchronize();
    return ctx.ring_write - ctx.ring_read;
}

void AudioCallback(const lisa_audio_event_t *event, void *user_data)
{
    auto *ctx = static_cast<WakeWordContext *>(user_data);
    if (ctx == nullptr || !ctx->accepting_audio || event == nullptr ||
        event->record_buffer == nullptr || event->record_samples == 0u) {
        return;
    }

    const auto *input = static_cast<const int16_t *>(event->record_buffer);
    const uint32_t write = ctx->ring_write;
    const uint32_t read = ctx->ring_read;
    const uint32_t pending = write - read;
    const uint32_t free_samples = static_cast<uint32_t>(kPcmRingSamples) - pending;
    const uint32_t copy_samples = event->record_samples < free_samples ? event->record_samples : free_samples;
    const uint32_t index = write & static_cast<uint32_t>(kPcmRingSamples - 1u);
    const uint32_t first = copy_samples < kPcmRingSamples - index ? copy_samples : kPcmRingSamples - index;

    if (first != 0u) {
        std::memcpy(&pcm_ring[index], input, first * sizeof(int16_t));
        std::memcpy(pcm_ring, input + first, (copy_samples - first) * sizeof(int16_t));
        __sync_synchronize();
        ctx->ring_write = write + copy_samples;
        ctx->captured_samples += copy_samples;
    }
    ctx->dropped_samples += event->record_samples - copy_samples;

    const uint32_t new_pending = pending + copy_samples;
    if (new_pending > ctx->max_pending_samples) {
        ctx->max_pending_samples = new_pending;
    }
    if (ctx->inference_task != nullptr) {
        xTaskNotifyGive(ctx->inference_task);
    }
}

size_t ReadPcm(WakeWordContext &ctx)
{
    const uint32_t read = ctx.ring_read;
    __sync_synchronize();
    const uint32_t available = ctx.ring_write - read;
    const uint32_t count = available < kPcmScratchSamples ? available : kPcmScratchSamples;
    if (count == 0u) {
        return 0u;
    }

    const uint32_t index = read & static_cast<uint32_t>(kPcmRingSamples - 1u);
    const uint32_t first = count < kPcmRingSamples - index ? count : kPcmRingSamples - index;
    std::memcpy(pcm_scratch, &pcm_ring[index], first * sizeof(int16_t));
    std::memcpy(pcm_scratch + first, pcm_ring, (count - first) * sizeof(int16_t));
    __sync_synchronize();
    ctx.ring_read = read + count;
    ctx.processed_samples += count;
    return count;
}

void Postprocess(WakeWordContext &ctx, const TfLiteTensor &output, uint64_t cycles)
{
    const uint8_t raw = output.data.uint8[0];
    float probability = output.params.scale > 0.0f
                            ? (static_cast<int32_t>(raw) - output.params.zero_point) * output.params.scale
                            : raw * 0.00390625f;
    if (probability < 0.0f) probability = 0.0f;
    if (probability > 1.0f) probability = 1.0f;

    ctx.recent_probabilities[ctx.probability_index] = probability;
    ctx.probability_index = (ctx.probability_index + 1u) % kSlidingWindowSize;

    float average = 0.0f;
    for (float value : ctx.recent_probabilities) {
        average += value;
    }
    average /= kSlidingWindowSize;

    ++ctx.inference_count;
    if ((ctx.inference_count % 20u) == 0u || probability > 0.1f || average > 0.1f) {
        LOGI("inference #%u: value=%u probability=%.3f average=%.3f invoke=%llu cycles "
             "pending=%u captured=%u processed=%u dropped=%u max_pending=%u "
             "invoke_failures=%u detections=%u",
             ctx.inference_count, raw, probability, average,
             static_cast<unsigned long long>(cycles), PcmPending(ctx), ctx.captured_samples,
             ctx.processed_samples, ctx.dropped_samples, ctx.max_pending_samples,
             ctx.invoke_failures, ctx.detections);
    }

    if (!ctx.detection_armed) {
        if (ctx.cooldown_slices_remaining == 0u && average <= kProbabilityReleaseCutoff) {
            ++ctx.release_inference_count;
            if (ctx.release_inference_count >= kReleaseInferenceCount) {
                ctx.detection_armed = true;
                ctx.release_inference_count = 0u;
                LOGI("wake word detector rearmed: probability=%.3f release=%.3f",
                     average, kProbabilityReleaseCutoff);
            }
        } else {
            ctx.release_inference_count = 0u;
        }
        return;
    }

    if (ctx.cooldown_slices_remaining == 0u && average > kProbabilityCutoff) {
        ++ctx.detections;
        LOGW("WAKE WORD DETECTED: probability=%.3f cutoff=%.3f", average, kProbabilityCutoff);
        ctx.detection_armed = false;
        ctx.cooldown_slices_remaining = kDetectionCooldownSlices;
        ctx.release_inference_count = 0u;
    }
}

void ProcessFeatures(WakeWordContext &ctx, const FrontendOutput &output)
{
    if (output.size != kFeatureSize) {
        return;
    }

    if (ctx.cooldown_slices_remaining > 0u) {
        --ctx.cooldown_slices_remaining;
    }
    int8_t *destination = &ctx.feature_window[ctx.feature_stride * kFeatureSize];
    for (size_t i = 0; i < kFeatureSize; ++i) {
        int32_t value = ((static_cast<int32_t>(output.values[i]) * 256) + 333) / 666 - 128;
        if (value < -128) value = -128;
        if (value > 127) value = 127;
        destination[i] = static_cast<int8_t>(value);
    }
    ++ctx.feature_frames;
    ++ctx.feature_stride;
    if (ctx.feature_stride < kModelStride) {
        return;
    }
    ctx.feature_stride = 0u;

    TfLiteTensor *input = ctx.interpreter->input(0);
    std::memcpy(input->data.int8, ctx.feature_window, sizeof(ctx.feature_window));
    const uint64_t start = __get_rv_cycle();
    if (ctx.interpreter->Invoke() != kTfLiteOk) {
        ++ctx.invoke_failures;
        return;
    }
    const uint64_t cycles = __get_rv_cycle() - start;
    const TfLiteTensor *output_tensor = ctx.interpreter->output(0);
    if (output_tensor != nullptr && output_tensor->type == kTfLiteUInt8 && output_tensor->bytes >= 1u) {
        Postprocess(ctx, *output_tensor, cycles);
    }
}

void ProcessPcm(WakeWordContext &ctx, const int16_t *samples, size_t count)
{
    size_t consumed = 0u;
    while (consumed < count) {
        size_t samples_read = 0u;
        const FrontendOutput output = FrontendProcessSamples(
            &ctx.frontend, samples + consumed, count - consumed, &samples_read);
        if (samples_read == 0u) {
            break;
        }
        consumed += samples_read;
        ProcessFeatures(ctx, output);
    }
}

void InferenceTask(void *argument)
{
    auto &ctx = *static_cast<WakeWordContext *>(argument);
    for (;;) {
        size_t samples;
        while ((samples = ReadPcm(ctx)) != 0u) {
            ProcessPcm(ctx, pcm_scratch, samples);
        }
        if (ctx.stop_requested && PcmPending(ctx) == 0u) {
            break;
        }
        (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    }

    ctx.inference_exited = true;
    ctx.inference_stack_free =
        static_cast<uint32_t>(uxTaskGetStackHighWaterMark(nullptr) * sizeof(StackType_t));
    ctx.inference_task = nullptr;
    if (ctx.controller_task != nullptr) {
        xTaskNotifyGive(ctx.controller_task);
    }
    vTaskDelete(nullptr);
}

bool RegisterOps(WakeWordOpResolver &resolver)
{
    return resolver.AddCallOnce() == kTfLiteOk && resolver.AddVarHandle() == kTfLiteOk &&
           resolver.AddReshape() == kTfLiteOk && resolver.AddReadVariable() == kTfLiteOk &&
           resolver.AddStridedSlice() == kTfLiteOk && resolver.AddConcatenation() == kTfLiteOk &&
           resolver.AddAssignVariable() == kTfLiteOk &&
           resolver.AddConv2D(tflite::luna::Register_CONV_2D_INT8()) == kTfLiteOk &&
           resolver.AddMul() == kTfLiteOk && resolver.AddAdd() == kTfLiteOk &&
           resolver.AddMean() == kTfLiteOk &&
           resolver.AddFullyConnected(tflite::luna::Register_FULLY_CONNECTED_INT8()) == kTfLiteOk &&
           resolver.AddLogistic() == kTfLiteOk && resolver.AddQuantize() == kTfLiteOk &&
           resolver.AddDepthwiseConv2D(tflite::luna::Register_DEPTHWISE_CONV_2D_INT8()) == kTfLiteOk &&
           resolver.AddAveragePool2D() == kTfLiteOk && resolver.AddMaxPool2D() == kTfLiteOk &&
           resolver.AddPad() == kTfLiteOk && resolver.AddPack() == kTfLiteOk &&
           resolver.AddSplitV() == kTfLiteOk;
}

void StopPipeline(WakeWordContext &ctx)
{
    ctx.accepting_audio = false;
    if (ctx.recording_started) {
        (void)lisa_audio_record_stop(ctx.audio);
        ctx.recording_started = false;
    }
    if (ctx.callback_registered) {
        (void)lisa_audio_unregister_callback(ctx.audio, AudioCallback);
        ctx.callback_registered = false;
    }
    if (ctx.inference_task != nullptr) {
        ctx.stop_requested = true;
        xTaskNotifyGive(ctx.inference_task);
        while (!ctx.inference_exited) {
            (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        }
    }
}

void CleanupRuntime(WakeWordContext &ctx)
{
    StopPipeline(ctx);
    if (ctx.frontend_initialized) {
        FrontendFreeStateContents(&ctx.frontend);
        ctx.frontend_initialized = false;
    }
    if (ctx.interpreter != nullptr) {
        ctx.interpreter->~MicroInterpreter();
        ctx.interpreter = nullptr;
    }
}

int Run()
{
    auto &ctx = context;
    ctx.controller_task = xTaskGetCurrentTaskHandle();
    ctx.cooldown_slices_remaining = kDetectionCooldownSlices;
    ctx.release_inference_count = 0u;
    ctx.detection_armed = true;
    ctx.accepting_audio = false;
    ctx.stop_requested = false;
    ctx.inference_exited = false;
    ctx.frontend_initialized = false;
    ctx.callback_registered = false;
    ctx.recording_started = false;
    ctx.ring_write = 0u;
    ctx.ring_read = 0u;
    ctx.captured_samples = 0u;
    ctx.dropped_samples = 0u;
    ctx.max_pending_samples = 0u;
    ctx.processed_samples = 0u;
    ctx.feature_frames = 0u;
    ctx.inference_count = 0u;
    ctx.invoke_failures = 0u;
    ctx.detections = 0u;
    ctx.inference_stack_free = 0u;
    ctx.feature_stride = 0u;
    ctx.probability_index = 0u;
    std::memset(&ctx.frontend, 0, sizeof(ctx.frontend));
    std::memset(ctx.feature_window, 0, sizeof(ctx.feature_window));
    std::memset(ctx.recent_probabilities, 0, sizeof(ctx.recent_probabilities));

    luna_platform_init();
    luna_platform_configure_tensor_arena(tensor_arena, sizeof(tensor_arena));
    const tflite::Model *model = tflite::GetModel(g_micro_wake_word_model);
    if (model == nullptr || model->version() != TFLITE_SCHEMA_VERSION || !RegisterOps(ctx.resolver)) {
        return -1;
    }

    ctx.allocator = tflite::MicroAllocator::Create(tensor_arena, sizeof(tensor_arena));
    if (ctx.allocator == nullptr) return -2;
    ctx.variables = tflite::MicroResourceVariables::Create(ctx.allocator, 4096);
    if (ctx.variables == nullptr) return -2;
    ctx.interpreter = new (interpreter_storage)
        tflite::MicroInterpreter(model, ctx.resolver, ctx.allocator, ctx.variables);
    if (ctx.interpreter->AllocateTensors() != kTfLiteOk) {
        CleanupRuntime(ctx);
        return -3;
    }

    TfLiteTensor *input = ctx.interpreter->input(0);
    const TfLiteTensor *output = ctx.interpreter->output(0);
    if (input == nullptr || input->type != kTfLiteInt8 || input->bytes != sizeof(ctx.feature_window) ||
        output == nullptr || output->type != kTfLiteUInt8 || output->bytes < 1u) {
        CleanupRuntime(ctx);
        return -4;
    }

    FrontendConfig frontend_config;
    FrontendFillConfigWithDefaults(&frontend_config);
    frontend_config.window.size_ms = 30;
    frontend_config.window.step_size_ms = 10;
    frontend_config.filterbank.num_channels = 40;
    frontend_config.filterbank.lower_band_limit = 125.0f;
    frontend_config.filterbank.upper_band_limit = 7500.0f;
    frontend_config.noise_reduction.smoothing_bits = 10;
    frontend_config.noise_reduction.even_smoothing = 0.025f;
    frontend_config.noise_reduction.odd_smoothing = 0.06f;
    frontend_config.noise_reduction.min_signal_remaining = 0.05f;
    frontend_config.pcan_gain_control.enable_pcan = 1;
    frontend_config.pcan_gain_control.strength = 0.95f;
    frontend_config.pcan_gain_control.offset = 80.0f;
    frontend_config.pcan_gain_control.gain_bits = 21;
    frontend_config.log_scale.enable_log = 1;
    frontend_config.log_scale.scale_shift = 6;
    if (!FrontendPopulateState(&frontend_config, &ctx.frontend, 16000)) {
        CleanupRuntime(ctx);
        return -5;
    }
    ctx.frontend_initialized = true;

    ctx.inference_task = xTaskCreateStatic(
        InferenceTask, "wake_inference", sizeof(inference_stack) / sizeof(inference_stack[0]), &ctx,
        configMAX_PRIORITIES - CONFIG_LISA_AUDIO_DISPATCH_TASK_PRIORITY - 2,
        inference_stack, &inference_tcb);
    if (ctx.inference_task == nullptr) {
        CleanupRuntime(ctx);
        return -6;
    }

    ctx.audio = lisa_device_get("audio0");
    if (ctx.audio == nullptr) {
        CleanupRuntime(ctx);
        return -7;
    }
    if (lisa_audio_register_callback(ctx.audio, AudioCallback, &ctx) != LISA_DEVICE_OK) {
        CleanupRuntime(ctx);
        return -8;
    }
    ctx.callback_registered = true;

    const lisa_audio_record_config_t record_config = {
        .format = {LISA_AUDIO_RATE_16K, LISA_AUDIO_CH_LEFT, LISA_AUDIO_BIT_16},
        .gain = {16, 8},
        .enable_hpf = true,
        .differential_input = true,
    };
    if (lisa_audio_record_config(ctx.audio, &record_config) != LISA_DEVICE_OK) {
        CleanupRuntime(ctx);
        return -9;
    }

    ctx.accepting_audio = true;
    if (lisa_audio_record_start(ctx.audio) != LISA_DEVICE_OK) {
        CleanupRuntime(ctx);
        return -10;
    }
    ctx.recording_started = true;
    LOGI("asynchronous microphone pipeline started; running continuously");
    for (;;) {
        vTaskDelay(portMAX_DELAY);
    }
}

void ControllerTask(void *)
{
    const int result = Run();
    LOGI("micro wake word result=%d", result);
    vTaskDelete(nullptr);
}

}  // namespace

int main(int, char **)
{
    return xTaskCreateStatic(ControllerTask, "micro_wake_word",
                             sizeof(controller_stack) / sizeof(controller_stack[0]), nullptr,
                             configMAX_PRIORITIES - 2, controller_stack, &controller_tcb) != nullptr
               ? 0
               : -1;
}
