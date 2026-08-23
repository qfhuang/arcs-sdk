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
#include "tensorflow/lite/micro/kernels/luna/pooling.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "tensorflow/lite/c/builtin_op_data.h"
#include "tensorflow/lite/c/common.h"
#include "tensorflow/lite/kernels/internal/compatibility.h"
#include "tensorflow/lite/micro/kernels/kernel_util.h"
#include "tensorflow/lite/micro/kernels/luna/activation_utils.h"
#include "tensorflow/lite/micro/kernels/luna/memory_config.h"
#include "tensorflow/lite/micro/kernels/luna/pooling_int8.h"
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
constexpr int kPoolingInputTensor = 0;
constexpr int kPoolingOutputTensor = 0;

struct PoolingKernelData {
  PoolingInt8Params params;
  int input_bytes;
  int output_bytes;
  int scratch_bytes;
  bool can_use_luna;
};

LunaKernelProfileStats g_max_pool_luna_profile;
LunaKernelProfileStats g_average_pool_luna_profile;
LunaKernelProfileStats g_fallback_profile;
LunaKernelProfileBreakdown g_max_pool_luna_breakdown;
LunaKernelProfileBreakdown g_average_pool_luna_breakdown;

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

int ComputePaddingBefore(TfLitePadding padding, int input_size,
                         int output_size, int filter_size, int stride) {
  if (padding == kTfLitePaddingValid) {
    return 0;
  }

  const int total_padding =
      std::max(0, (output_size - 1) * stride + filter_size - input_size);
  return total_padding / 2;
}

bool HasSymmetricPadding(TfLitePadding padding, int input_size, int output_size,
                         int filter_size, int stride) {
  if (padding == kTfLitePaddingValid) {
    return true;
  }

  const int total_padding =
      std::max(0, (output_size - 1) * stride + filter_size - input_size);
  return (total_padding % 2) == 0;
}

void* PoolingInit(TfLiteContext* context, const char*, size_t) {
  TFLITE_DCHECK(context->AllocatePersistentBuffer != nullptr);
  void* buffer =
      context->AllocatePersistentBuffer(context, sizeof(PoolingKernelData));
  if (buffer != nullptr) {
    std::memset(buffer, 0, sizeof(PoolingKernelData));
  }
  return buffer;
}

TfLiteStatus PoolingPrepare(TfLiteContext* context, TfLiteNode* node,
                            PoolingInt8Type type) {
  MicroContext* micro_context = GetMicroContext(context);
  TF_LITE_ENSURE(context, node->user_data != nullptr);
  TF_LITE_ENSURE(context, node->builtin_data != nullptr);
  auto* data = static_cast<PoolingKernelData*>(node->user_data);
  const auto* pool_params =
      static_cast<const TfLitePoolParams*>(node->builtin_data);

  TfLiteTensor* input =
      micro_context->AllocateTempInputTensor(node, kPoolingInputTensor);
  TF_LITE_ENSURE(context, input != nullptr);
  TfLiteTensor* output =
      micro_context->AllocateTempOutputTensor(node, kPoolingOutputTensor);
  TF_LITE_ENSURE(context, output != nullptr);

  TF_LITE_ENSURE_EQ(context, input->type, kTfLiteInt8);
  TF_LITE_ENSURE_EQ(context, output->type, kTfLiteInt8);
  TF_LITE_ENSURE_EQ(context, input->dims->size, 4);
  TF_LITE_ENSURE_EQ(context, output->dims->size, 4);
  TF_LITE_ENSURE(context, pool_params->padding == kTfLitePaddingValid ||
                              pool_params->padding == kTfLitePaddingSame);

  data->params.input_zero_point = input->params.zero_point;
  data->params.output_zero_point = output->params.zero_point;
  data->params.output_right_shift =
      type == kPoolingInt8Average && pool_params->filter_height == 2 &&
              pool_params->filter_width == 2
          ? 2
          : 0;
  TF_LITE_ENSURE(context,
                 PopulateInt8ActivationRange(pool_params->activation, output,
                                             &data->params.activation_min,
                                             &data->params.activation_max));
  data->params.batches = input->dims->data[0];
  data->params.input_height = input->dims->data[1];
  data->params.input_width = input->dims->data[2];
  data->params.depth = input->dims->data[3];
  data->params.filter_height = pool_params->filter_height;
  data->params.filter_width = pool_params->filter_width;
  data->params.output_height = output->dims->data[1];
  data->params.output_width = output->dims->data[2];
  TF_LITE_ENSURE_EQ(context, output->dims->data[0], data->params.batches);
  TF_LITE_ENSURE_EQ(context, output->dims->data[3], data->params.depth);
  data->params.stride_height = pool_params->stride_height;
  data->params.stride_width = pool_params->stride_width;
  TF_LITE_ENSURE(context,
                 HasSymmetricPadding(pool_params->padding,
                                     data->params.input_height,
                                     data->params.output_height,
                                     data->params.filter_height,
                                     data->params.stride_height));
  TF_LITE_ENSURE(context,
                 HasSymmetricPadding(pool_params->padding,
                                     data->params.input_width,
                                     data->params.output_width,
                                     data->params.filter_width,
                                     data->params.stride_width));
  data->params.pad_height =
      ComputePaddingBefore(pool_params->padding, data->params.input_height,
                           data->params.output_height,
                           data->params.filter_height,
                           data->params.stride_height);
  data->params.pad_width =
      ComputePaddingBefore(pool_params->padding, data->params.input_width,
                           data->params.output_width,
                           data->params.filter_width,
                           data->params.stride_width);
  data->params.type = type;

  data->input_bytes = ElementCount(input->dims) * static_cast<int>(sizeof(int8_t));
  data->output_bytes =
      ElementCount(output->dims) * static_cast<int>(sizeof(int8_t));
  data->scratch_bytes = PoolingInt8ScratchBytes(data->params);
  data->can_use_luna = IsPoolingInt8SupportedByLuna(data->params);

  int shared_offset = 0;
  uintptr_t unused = 0;
  data->can_use_luna =
      data->can_use_luna &&
      AssignSharedRegion(data->input_bytes, &shared_offset, &unused) &&
      AssignSharedRegion(data->output_bytes, &shared_offset, &unused) &&
      AssignSharedRegion(data->scratch_bytes, &shared_offset, &unused);

  micro_context->DeallocateTempTfLiteTensor(input);
  micro_context->DeallocateTempTfLiteTensor(output);
  return kTfLiteOk;
}

TfLiteStatus MaxPoolPrepare(TfLiteContext* context, TfLiteNode* node) {
  return PoolingPrepare(context, node, kPoolingInt8Max);
}

TfLiteStatus AveragePoolPrepare(TfLiteContext* context, TfLiteNode* node) {
  return PoolingPrepare(context, node, kPoolingInt8Average);
}

TfLiteStatus PoolingEval(TfLiteContext* context, TfLiteNode* node) {
  const auto* data = static_cast<const PoolingKernelData*>(node->user_data);
  TF_LITE_ENSURE(context, data != nullptr);

  const TfLiteEvalTensor* input =
      tflite::micro::GetEvalInput(context, node, kPoolingInputTensor);
  TfLiteEvalTensor* output =
      tflite::micro::GetEvalOutput(context, node, kPoolingOutputTensor);
  TF_LITE_ENSURE(context, input != nullptr);
  TF_LITE_ENSURE(context, output != nullptr);

  const int8_t* input_data = tflite::micro::GetTensorData<int8_t>(input);
  int8_t* output_data = tflite::micro::GetTensorData<int8_t>(output);

  if (data->can_use_luna) {
    const uint64_t profile_start = LunaReadCycle();
    int shared_offset = 0;
    uintptr_t input_address = 0;
    uintptr_t output_address = 0;
    uintptr_t scratch_address = 0;
    const bool shared_ok =
        AssignSharedRegion(data->input_bytes, &shared_offset, &input_address) &&
        AssignSharedRegion(data->output_bytes, &shared_offset,
                           &output_address) &&
        AssignSharedRegion(data->scratch_bytes, &shared_offset,
                           &scratch_address);
    TF_LITE_ENSURE(context, shared_ok);

    auto* shared_input = reinterpret_cast<int8_t*>(input_address);
    auto* shared_output = reinterpret_cast<int8_t*>(output_address);
    auto* shared_scratch = reinterpret_cast<int8_t*>(scratch_address);
    LunaKernelProfileBreakdown* breakdown =
        data->params.type == kPoolingInt8Max ? &g_max_pool_luna_breakdown
                                             : &g_average_pool_luna_breakdown;

    uint64_t phase_start = LunaReadCycle();
    std::memcpy(shared_input, input_data, data->input_bytes);
    AddLunaKernelProfileSample(&breakdown->input_copy,
                               LunaReadCycle() - phase_start);

    phase_start = LunaReadCycle();
    const PoolingInt8Status status =
        PoolingInt8(data->params, shared_input, shared_output, shared_scratch,
                    data->scratch_bytes);
    AddLunaKernelProfileSample(&breakdown->luna_call,
                               LunaReadCycle() - phase_start);
    if (status == kPoolingInt8Ok) {
      phase_start = LunaReadCycle();
      std::memcpy(output_data, shared_output, data->output_bytes);
      AddLunaKernelProfileSample(&breakdown->output_copy,
                                 LunaReadCycle() - phase_start);
      if (data->params.type == kPoolingInt8Max) {
        AddLunaKernelProfileSample(&g_max_pool_luna_profile,
                                   LunaReadCycle() - profile_start);
      } else {
        AddLunaKernelProfileSample(&g_average_pool_luna_profile,
                                   LunaReadCycle() - profile_start);
      }
      return kTfLiteOk;
    }

    MicroPrintf("LUNA pooling_int8 failed: %d", static_cast<int>(status));
    return kTfLiteError;
  }

  const uint64_t profile_start = LunaReadCycle();
  PoolingInt8Reference(data->params, input_data, output_data);
  AddLunaKernelProfileSample(&g_fallback_profile,
                             LunaReadCycle() - profile_start);
  return kTfLiteOk;
}

}  // namespace

TFLMRegistration Register_MAX_POOL_2D_INT8() {
  return tflite::micro::RegisterOp(PoolingInit, MaxPoolPrepare, PoolingEval);
}

TFLMRegistration Register_AVERAGE_POOL_2D_INT8() {
  return tflite::micro::RegisterOp(PoolingInit, AveragePoolPrepare,
                                   PoolingEval);
}

void ResetPoolingInt8KernelStats() {
  ResetLunaKernelProfileStats(&g_max_pool_luna_profile);
  ResetLunaKernelProfileStats(&g_average_pool_luna_profile);
  ResetLunaKernelProfileStats(&g_fallback_profile);
  ResetLunaKernelProfileBreakdown(&g_max_pool_luna_breakdown);
  ResetLunaKernelProfileBreakdown(&g_average_pool_luna_breakdown);
  ResetPoolingInt8InternalProfile();
}

int MaxPool2DInt8LunaEvalCount() {
  return g_max_pool_luna_profile.eval_count;
}

int AveragePool2DInt8LunaEvalCount() {
  return g_average_pool_luna_profile.eval_count;
}

int PoolingInt8FallbackEvalCount() { return g_fallback_profile.eval_count; }

LunaKernelProfileStats MaxPool2DInt8LunaProfile() {
  return g_max_pool_luna_profile;
}

LunaKernelProfileStats AveragePool2DInt8LunaProfile() {
  return g_average_pool_luna_profile;
}

LunaKernelProfileStats PoolingInt8FallbackProfile() {
  return g_fallback_profile;
}

LunaKernelProfileBreakdown MaxPool2DInt8LunaBreakdown() {
  return g_max_pool_luna_breakdown;
}

LunaKernelProfileBreakdown AveragePool2DInt8LunaBreakdown() {
  return g_average_pool_luna_breakdown;
}

}  // namespace luna
}  // namespace tflite
