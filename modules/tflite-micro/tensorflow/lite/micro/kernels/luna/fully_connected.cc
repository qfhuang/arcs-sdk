/* Copyright 2026 The TensorFlow Authors. All Rights Reserved.

Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at

    http://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software
distributed under the License is distributed on an "AS IS" BASIS,
WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
See the License for the specific language governing permissions and
limitations under the License.
==============================================================================*/
#include "tensorflow/lite/micro/kernels/luna/fully_connected.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "tensorflow/lite/c/builtin_op_data.h"
#include "tensorflow/lite/c/common.h"
#include "tensorflow/lite/kernels/internal/compatibility.h"
#include "tensorflow/lite/kernels/internal/quantization_util.h"
#include "tensorflow/lite/micro/kernels/kernel_util.h"
#include "tensorflow/lite/micro/kernels/luna/activation_utils.h"
#include "tensorflow/lite/micro/kernels/luna/fully_connected_int8.h"
#include "tensorflow/lite/micro/kernels/luna/memory_config.h"
#include "tensorflow/lite/micro/kernels/luna/quantization_utils.h"
#include "tensorflow/lite/micro/micro_context.h"
#include "tensorflow/lite/micro/micro_log.h"

namespace tflite {
namespace luna {
namespace {

constexpr uintptr_t kLunaSharedWorkspaceBase = kLunaWorkspaceBase;
constexpr int kLunaSharedWorkspaceBytes =
    kLunaWorkspaceBytes < 64 * 1024
        ? static_cast<int>(kLunaWorkspaceBytes)
        : 64 * 1024;
constexpr int kTensorAlignment = 16;
constexpr int kFullyConnectedInputTensor = 0;
constexpr int kFullyConnectedWeightsTensor = 1;
constexpr int kFullyConnectedBiasTensor = 2;
constexpr int kFullyConnectedOutputTensor = 0;

struct FullyConnectedKernelData {
  FullyConnectedInt8Params params;
  int32_t* output_multiplier;
  int* output_shift;
  int batches;
  int accum_depth;
  int output_depth;
  int input_bytes;
  int filter_bytes;
  int bias_bytes;
  int output_bytes;
  int scratch_bytes;
  int tile_output_depth;
  int tile_filter_bytes;
  int tile_bias_bytes;
  int tile_output_bytes;
  bool has_bias;
  bool can_use_luna;
};

LunaKernelProfileStats g_luna_profile;
LunaKernelProfileStats g_fallback_profile;
LunaKernelProfileBreakdown g_luna_breakdown;

int AlignUp(int value, int alignment) {
  return (value + alignment - 1) & ~(alignment - 1);
}

int ElementCount(const TfLiteIntArray* dims) {
  if (dims == nullptr || dims->size <= 0) {
    return 0;
  }

  int count = 1;
  for (int i = 0; i < dims->size; ++i) {
    count *= dims->data[i];
  }
  return count;
}

int LastDim(const TfLiteIntArray* dims) {
  if (dims == nullptr || dims->size <= 0) {
    return 0;
  }
  return dims->data[dims->size - 1];
}

bool AssignSharedRegion(int bytes, int* offset, uintptr_t* address) {
  const int aligned_offset = AlignUp(*offset, kTensorAlignment);
  const int aligned_bytes = AlignUp(bytes, kTensorAlignment);
  if (aligned_offset < 0 || aligned_bytes < 0 ||
      aligned_offset + aligned_bytes > kLunaSharedWorkspaceBytes) {
    return false;
  }

  *address = kLunaSharedWorkspaceBase + aligned_offset;
  *offset = aligned_offset + aligned_bytes;
  return true;
}

bool FitsSharedWorkspace(const FullyConnectedKernelData& data,
                         int tile_output_depth) {
  int shared_offset = 0;
  uintptr_t unused = 0;
  const int tile_filter_bytes = data.accum_depth * tile_output_depth;
  const int tile_bias_bytes =
      data.has_bias ? tile_output_depth * static_cast<int>(sizeof(int32_t)) : 0;
  const int tile_output_bytes = data.batches * tile_output_depth;
  const int tile_scratch_bytes = FullyConnectedInt8RequantizedScratchBytes(
      data.batches, data.accum_depth, tile_output_depth);
  return AssignSharedRegion(data.input_bytes, &shared_offset, &unused) &&
         AssignSharedRegion(tile_filter_bytes, &shared_offset, &unused) &&
         AssignSharedRegion(tile_bias_bytes, &shared_offset, &unused) &&
         AssignSharedRegion(tile_output_bytes, &shared_offset, &unused) &&
         AssignSharedRegion(tile_scratch_bytes, &shared_offset, &unused);
}

int FindTileOutputDepth(const FullyConnectedKernelData& data) {
  for (int tile_output_depth = data.output_depth; tile_output_depth > 0;
       --tile_output_depth) {
    if (FitsSharedWorkspace(data, tile_output_depth)) {
      return tile_output_depth;
    }
  }
  return 0;
}

TfLiteStatus PopulatePerChannelQuantization(TfLiteContext* context,
                                            const TfLiteTensor* input,
                                            const TfLiteTensor* filter,
                                            const TfLiteTensor* output,
                                            int output_depth,
                                            int32_t* output_multiplier,
                                            int* output_shift) {
  TF_LITE_ENSURE_EQ(context, filter->quantization.type,
                    kTfLiteAffineQuantization);
  const auto* affine_quantization =
      static_cast<TfLiteAffineQuantization*>(filter->quantization.params);
  TF_LITE_ENSURE(context, affine_quantization != nullptr);
  TF_LITE_ENSURE(context, affine_quantization->scale != nullptr);
  TF_LITE_ENSURE(context, affine_quantization->scale->size == 1 ||
                              affine_quantization->scale->size ==
                                  output_depth);

  const bool is_per_channel = affine_quantization->scale->size > 1;
  const double input_scale = static_cast<double>(input->params.scale);
  const double output_scale = static_cast<double>(output->params.scale);
  for (int i = 0; i < output_depth; ++i) {
    const double filter_scale = static_cast<double>(
        affine_quantization->scale->data[is_per_channel ? i : 0]);
    QuantizeMultiplier(input_scale * filter_scale / output_scale,
                       &output_multiplier[i], &output_shift[i]);
  }
  return kTfLiteOk;
}

bool FilterZeroPointsAreZero(const TfLiteTensor* filter, int output_depth) {
  if (filter->quantization.type != kTfLiteAffineQuantization) {
    return filter->params.zero_point == 0;
  }
  const auto* affine_quantization =
      static_cast<TfLiteAffineQuantization*>(filter->quantization.params);
  if (affine_quantization == nullptr ||
      affine_quantization->zero_point == nullptr ||
      affine_quantization->zero_point->size == 0) {
    return filter->params.zero_point == 0;
  }
  if (affine_quantization->zero_point->size != 1 &&
      affine_quantization->zero_point->size != output_depth) {
    return false;
  }
  for (int i = 0; i < affine_quantization->zero_point->size; ++i) {
    if (affine_quantization->zero_point->data[i] != 0) {
      return false;
    }
  }
  return true;
}

void FullyConnectedReferencePerChannel(const FullyConnectedKernelData& data,
                                       const int8_t* input_data,
                                       const int8_t* filter_data,
                                       const int32_t* bias_data,
                                       int8_t* output_data) {
  for (int batch = 0; batch < data.batches; ++batch) {
    for (int out_c = 0; out_c < data.output_depth; ++out_c) {
      int32_t acc = bias_data == nullptr ? 0 : bias_data[out_c];
      for (int depth = 0; depth < data.accum_depth; ++depth) {
        const int32_t input_value =
            input_data[batch * data.accum_depth + depth] -
            data.params.input_zero_point;
        const int32_t filter_value =
            filter_data[out_c * data.accum_depth + depth] -
            data.params.filter_zero_point;
        acc += input_value * filter_value;
      }
      acc = MultiplyByQuantizedMultiplier(acc, data.output_multiplier[out_c],
                                          data.output_shift[out_c]);
      acc += data.params.output_zero_point;
      acc = std::max(acc, data.params.activation_min);
      acc = std::min(acc, data.params.activation_max);
      output_data[batch * data.output_depth + out_c] =
          static_cast<int8_t>(acc);
    }
  }
}

void* FullyConnectedInit(TfLiteContext* context, const char*, size_t) {
  TFLITE_DCHECK(context->AllocatePersistentBuffer != nullptr);
  void* buffer = context->AllocatePersistentBuffer(
      context, sizeof(FullyConnectedKernelData));
  if (buffer != nullptr) {
    std::memset(buffer, 0, sizeof(FullyConnectedKernelData));
  }
  return buffer;
}

TfLiteStatus FullyConnectedPrepare(TfLiteContext* context, TfLiteNode* node) {
  MicroContext* micro_context = GetMicroContext(context);
  TF_LITE_ENSURE(context, node->user_data != nullptr);
  TF_LITE_ENSURE(context, node->builtin_data != nullptr);
  auto* data = static_cast<FullyConnectedKernelData*>(node->user_data);
  const auto* fc_params =
      static_cast<const TfLiteFullyConnectedParams*>(node->builtin_data);

  TfLiteTensor* input =
      micro_context->AllocateTempInputTensor(node, kFullyConnectedInputTensor);
  TF_LITE_ENSURE(context, input != nullptr);
  TfLiteTensor* filter = micro_context->AllocateTempInputTensor(
      node, kFullyConnectedWeightsTensor);
  TF_LITE_ENSURE(context, filter != nullptr);
  TfLiteTensor* bias =
      micro_context->AllocateTempInputTensor(node, kFullyConnectedBiasTensor);
  TfLiteTensor* output = micro_context->AllocateTempOutputTensor(
      node, kFullyConnectedOutputTensor);
  TF_LITE_ENSURE(context, output != nullptr);

  TF_LITE_ENSURE_EQ(context, input->type, kTfLiteInt8);
  TF_LITE_ENSURE_EQ(context, filter->type, kTfLiteInt8);
  TF_LITE_ENSURE_EQ(context, output->type, kTfLiteInt8);
  if (bias != nullptr) {
    TF_LITE_ENSURE_EQ(context, bias->type, kTfLiteInt32);
  }

  const int accum_depth = LastDim(filter->dims);
  const int output_depth =
      filter->dims != nullptr && filter->dims->size > 0
          ? filter->dims->data[0]
          : 0;
  const int input_elements = ElementCount(input->dims);
  const int output_elements = ElementCount(output->dims);
  TF_LITE_ENSURE(context, accum_depth > 0);
  TF_LITE_ENSURE_EQ(context, input_elements % accum_depth, 0);

  data->batches = input_elements / accum_depth;
  data->accum_depth = accum_depth;
  data->output_depth = output_depth;
  data->input_bytes = input_elements * static_cast<int>(sizeof(int8_t));
  data->filter_bytes = ElementCount(filter->dims) * static_cast<int>(sizeof(int8_t));
  data->bias_bytes =
      bias == nullptr ? 0 : output_depth * static_cast<int>(sizeof(int32_t));
  data->output_bytes = output_elements * static_cast<int>(sizeof(int8_t));
  data->has_bias = bias != nullptr;

  TF_LITE_ENSURE_EQ(context, output_elements, data->batches * output_depth);
  if (data->has_bias) {
    TF_LITE_ENSURE_EQ(context, ElementCount(bias->dims), output_depth);
  }

  data->params.input_zero_point = input->params.zero_point;
  data->params.filter_zero_point = filter->params.zero_point;
  data->params.output_zero_point = output->params.zero_point;
  data->params.output_right_shift = 0;
  TF_LITE_ENSURE(context,
                 PopulateInt8ActivationRange(fc_params->activation, output,
                                             &data->params.activation_min,
                                             &data->params.activation_max));
  data->output_multiplier =
      static_cast<int32_t*>(context->AllocatePersistentBuffer(
          context, data->output_depth * sizeof(int32_t)));
  data->output_shift = static_cast<int*>(
      context->AllocatePersistentBuffer(context,
                                        data->output_depth * sizeof(int)));
  TF_LITE_ENSURE(context, data->output_multiplier != nullptr);
  TF_LITE_ENSURE(context, data->output_shift != nullptr);
  TF_LITE_ENSURE_STATUS(PopulatePerChannelQuantization(
      context, input, filter, output, data->output_depth,
      data->output_multiplier, data->output_shift));

  data->can_use_luna =
      IsFullyConnectedInt8RequantizedSupportedByLuna(
          data->params, data->batches, data->accum_depth, data->output_depth) &&
      FilterZeroPointsAreZero(filter, data->output_depth);

  data->tile_output_depth = data->can_use_luna ? FindTileOutputDepth(*data) : 0;
  data->can_use_luna = data->tile_output_depth > 0;
  data->tile_filter_bytes = data->accum_depth * data->tile_output_depth;
  data->tile_bias_bytes =
      data->has_bias
          ? data->tile_output_depth * static_cast<int>(sizeof(int32_t))
          : 0;
  data->tile_output_bytes = data->batches * data->tile_output_depth;
  data->scratch_bytes = FullyConnectedInt8RequantizedScratchBytes(
      data->batches, data->accum_depth, data->tile_output_depth);

  micro_context->DeallocateTempTfLiteTensor(input);
  micro_context->DeallocateTempTfLiteTensor(filter);
  if (bias != nullptr) {
    micro_context->DeallocateTempTfLiteTensor(bias);
  }
  micro_context->DeallocateTempTfLiteTensor(output);
  return kTfLiteOk;
}

TfLiteStatus FullyConnectedEval(TfLiteContext* context, TfLiteNode* node) {
  const auto* data =
      static_cast<const FullyConnectedKernelData*>(node->user_data);
  TF_LITE_ENSURE(context, data != nullptr);

  const TfLiteEvalTensor* input = tflite::micro::GetEvalInput(
      context, node, kFullyConnectedInputTensor);
  const TfLiteEvalTensor* filter = tflite::micro::GetEvalInput(
      context, node, kFullyConnectedWeightsTensor);
  const TfLiteEvalTensor* bias = tflite::micro::GetEvalInput(
      context, node, kFullyConnectedBiasTensor);
  TfLiteEvalTensor* output = tflite::micro::GetEvalOutput(
      context, node, kFullyConnectedOutputTensor);
  TF_LITE_ENSURE(context, input != nullptr);
  TF_LITE_ENSURE(context, filter != nullptr);
  TF_LITE_ENSURE(context, output != nullptr);

  const int8_t* input_data = tflite::micro::GetTensorData<int8_t>(input);
  const int8_t* filter_data = tflite::micro::GetTensorData<int8_t>(filter);
  const int32_t* bias_data =
      tflite::micro::GetOptionalTensorData<int32_t>(bias);
  int8_t* output_data = tflite::micro::GetTensorData<int8_t>(output);

  if (data->can_use_luna) {
    const uint64_t profile_start = LunaReadCycle();
    int shared_offset = 0;
    uintptr_t input_address = 0;
    uintptr_t filter_address = 0;
    uintptr_t bias_address = 0;
    uintptr_t output_address = 0;
    uintptr_t scratch_address = 0;
    const bool shared_ok =
        AssignSharedRegion(data->input_bytes, &shared_offset, &input_address) &&
        AssignSharedRegion(data->tile_filter_bytes, &shared_offset,
                           &filter_address) &&
        AssignSharedRegion(data->tile_bias_bytes, &shared_offset,
                           &bias_address) &&
        AssignSharedRegion(data->tile_output_bytes, &shared_offset,
                           &output_address) &&
        AssignSharedRegion(data->scratch_bytes, &shared_offset,
                           &scratch_address);
    TF_LITE_ENSURE(context, shared_ok);

    auto* shared_input = reinterpret_cast<int8_t*>(input_address);
    auto* shared_filter = reinterpret_cast<int8_t*>(filter_address);
    auto* shared_bias = reinterpret_cast<int32_t*>(bias_address);
    auto* shared_output = reinterpret_cast<int8_t*>(output_address);
    auto* shared_scratch = reinterpret_cast<int8_t*>(scratch_address);

    uint64_t phase_start = LunaReadCycle();
    std::memcpy(shared_input, input_data, data->input_bytes);
    AddLunaKernelProfileSample(&g_luna_breakdown.input_copy,
                               LunaReadCycle() - phase_start);

    for (int tile_start = 0; tile_start < data->output_depth;
         tile_start += data->tile_output_depth) {
      const int current_output_depth =
          std::min(data->tile_output_depth, data->output_depth - tile_start);
      const int filter_tile_bytes = data->accum_depth * current_output_depth;
      const int bias_tile_bytes =
          current_output_depth * static_cast<int>(sizeof(int32_t));
      const int output_tile_bytes = data->batches * current_output_depth;

      phase_start = LunaReadCycle();
      std::memcpy(shared_filter,
                  filter_data + tile_start * data->accum_depth,
                  filter_tile_bytes);
      AddLunaKernelProfileSample(&g_luna_breakdown.filter_copy,
                                 LunaReadCycle() - phase_start);

      if (data->has_bias) {
        phase_start = LunaReadCycle();
        std::memcpy(shared_bias, bias_data + tile_start, bias_tile_bytes);
        AddLunaKernelProfileSample(&g_luna_breakdown.bias_copy,
                                   LunaReadCycle() - phase_start);
      }

      phase_start = LunaReadCycle();
      const FullyConnectedInt8Status status = FullyConnectedInt8Requantized(
          data->params, shared_input, shared_filter,
          data->has_bias ? shared_bias : nullptr,
          data->output_multiplier + tile_start, data->output_shift + tile_start,
          data->batches, data->accum_depth, current_output_depth, shared_output,
          shared_scratch, data->scratch_bytes);
      AddLunaKernelProfileSample(&g_luna_breakdown.luna_call,
                                 LunaReadCycle() - phase_start);
      if (status != kFullyConnectedInt8Ok) {
        MicroPrintf("LUNA fully_connected_int8 failed: %d",
                    static_cast<int>(status));
        return kTfLiteError;
      }

      phase_start = LunaReadCycle();
      if (data->batches == 1) {
        std::memcpy(output_data + tile_start, shared_output,
                    output_tile_bytes);
      } else {
        for (int batch = 0; batch < data->batches; ++batch) {
          std::memcpy(output_data + batch * data->output_depth + tile_start,
                      shared_output + batch * current_output_depth,
                      current_output_depth);
        }
      }
      AddLunaKernelProfileSample(&g_luna_breakdown.output_copy,
                                 LunaReadCycle() - phase_start);
    }

    AddLunaKernelProfileSample(&g_luna_profile,
                               LunaReadCycle() - profile_start);
    return kTfLiteOk;
  }

  const uint64_t profile_start = LunaReadCycle();
  FullyConnectedReferencePerChannel(*data, input_data, filter_data, bias_data,
                                    output_data);
  AddLunaKernelProfileSample(&g_fallback_profile,
                             LunaReadCycle() - profile_start);
  return kTfLiteOk;
}

}  // namespace

TFLMRegistration Register_FULLY_CONNECTED_INT8() {
  return tflite::micro::RegisterOp(FullyConnectedInit, FullyConnectedPrepare,
                                   FullyConnectedEval);
}

void ResetFullyConnectedInt8KernelStats() {
  ResetLunaKernelProfileStats(&g_luna_profile);
  ResetLunaKernelProfileStats(&g_fallback_profile);
  ResetLunaKernelProfileBreakdown(&g_luna_breakdown);
  ResetFullyConnectedInt8InternalProfile();
}

int FullyConnectedInt8LunaEvalCount() { return g_luna_profile.eval_count; }

int FullyConnectedInt8FallbackEvalCount() {
  return g_fallback_profile.eval_count;
}

LunaKernelProfileStats FullyConnectedInt8LunaProfile() {
  return g_luna_profile;
}

LunaKernelProfileStats FullyConnectedInt8FallbackProfile() {
  return g_fallback_profile;
}

LunaKernelProfileBreakdown FullyConnectedInt8LunaBreakdown() {
  return g_luna_breakdown;
}

}  // namespace luna
}  // namespace tflite
