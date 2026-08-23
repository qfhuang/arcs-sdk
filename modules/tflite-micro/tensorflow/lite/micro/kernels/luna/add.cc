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
#include "tensorflow/lite/micro/kernels/luna/add.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "tensorflow/lite/c/builtin_op_data.h"
#include "tensorflow/lite/c/common.h"
#include "tensorflow/lite/kernels/internal/compatibility.h"
#include "tensorflow/lite/kernels/internal/quantization_util.h"
#include "tensorflow/lite/micro/kernels/kernel_util.h"
#include "tensorflow/lite/micro/kernels/luna/activation_utils.h"
#include "tensorflow/lite/micro/kernels/luna/memory_config.h"
#include "tensorflow/lite/micro/kernels/luna/profiling.h"
#include "tensorflow/lite/micro/kernels/luna/quantization_utils.h"
#include "tensorflow/lite/micro/micro_context.h"
#include "tensorflow/lite/micro/micro_log.h"

#if defined(LUNA_NPU)
extern "C" {
#include "luna/luna_basic_math.h"
}
#ifdef bool
#undef bool
#endif
#endif

namespace tflite {
namespace luna {
namespace {

constexpr uintptr_t kLunaSharedWorkspaceBase = kLunaWorkspaceBase;
constexpr int kLunaSharedWorkspaceBytes =
    kLunaWorkspaceBytes < 64 * 1024
        ? static_cast<int>(kLunaWorkspaceBytes)
        : 64 * 1024;
constexpr int kTensorAlignment = 16;
constexpr int kVectorAddAlignment = 32;
constexpr int kAddInputTensor1 = 0;
constexpr int kAddInputTensor2 = 1;
constexpr int kAddOutputTensor = 0;

struct AddKernelData {
  int input1_bytes;
  int input2_bytes;
  int output_bytes;
  int output_elements;
  bool same_shape;
  bool same_scale;
  int32_t input1_multiplier;
  int32_t input2_multiplier;
  int32_t output_multiplier;
  int input1_shift;
  int input2_shift;
  int output_shift;
  int left_shift;
  int32_t input1_zero_point;
  int32_t input2_zero_point;
  int32_t output_zero_point;
  int32_t activation_min;
  int32_t activation_max;
  bool can_use_reference;
  bool can_use_luna;
  bool can_use_quantized;
};

int g_luna_eval_count = 0;
int g_quantized_eval_count = 0;
int g_fallback_eval_count = 0;
LunaKernelProfileStats g_luna_profile;
LunaKernelProfileStats g_quantized_profile;
LunaKernelProfileStats g_fallback_profile;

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

bool SameScale(const TfLiteTensor* a, const TfLiteTensor* b) {
  constexpr float kTolerance = 1.0e-6f;
  return a != nullptr && b != nullptr &&
         std::fabs(a->params.scale - b->params.scale) <= kTolerance;
}

void ClampActivation(const AddKernelData& data, int8_t* output_data) {
  for (int i = 0; i < data.output_elements; ++i) {
    int32_t value = output_data[i];
    value = std::max(value, data.activation_min);
    value = std::min(value, data.activation_max);
    output_data[i] = static_cast<int8_t>(value);
  }
}

void AddInt8Quantized(const AddKernelData& data, const int8_t* input1_data,
                      const int8_t* input2_data, int8_t* output_data) {
  const int32_t input1_zero_point = data.input1_zero_point;
  const int32_t input2_zero_point = data.input2_zero_point;
  const int32_t output_zero_point = data.output_zero_point;
  const int32_t input1_multiplier = data.input1_multiplier;
  const int32_t input2_multiplier = data.input2_multiplier;
  const int32_t output_multiplier = data.output_multiplier;
  const int input1_shift = data.input1_shift;
  const int input2_shift = data.input2_shift;
  const int output_shift = data.output_shift;
  const int left_shift = data.left_shift;
  const int32_t activation_min = data.activation_min;
  const int32_t activation_max = data.activation_max;
  for (int i = 0; i < data.output_elements; ++i) {
    const int32_t input1_val =
        static_cast<int32_t>(input1_data[i]) - input1_zero_point;
    const int32_t input2_val =
        static_cast<int32_t>(input2_data[i]) - input2_zero_point;
    const int32_t shifted_input1_val = input1_val * (1 << left_shift);
    const int32_t shifted_input2_val = input2_val * (1 << left_shift);
    const int32_t scaled_input1_val =
        MultiplyByQuantizedMultiplierSmallerThanOneExp(
            shifted_input1_val, input1_multiplier, input1_shift);
    const int32_t scaled_input2_val =
        MultiplyByQuantizedMultiplierSmallerThanOneExp(
            shifted_input2_val, input2_multiplier, input2_shift);
    const int32_t raw_sum = scaled_input1_val + scaled_input2_val;
    int32_t value = MultiplyByQuantizedMultiplierSmallerThanOneExp(
                        raw_sum, output_multiplier, output_shift) +
                    output_zero_point;
    value = std::max(value, activation_min);
    value = std::min(value, activation_max);
    output_data[i] = static_cast<int8_t>(value);
  }
}

void* AddInit(TfLiteContext* context, const char*, size_t) {
  TFLITE_DCHECK(context->AllocatePersistentBuffer != nullptr);
  auto* buffer = static_cast<AddKernelData*>(
      context->AllocatePersistentBuffer(context, sizeof(AddKernelData)));
  if (buffer != nullptr) {
    std::memset(buffer, 0, sizeof(AddKernelData));
  }
  return buffer;
}

TfLiteStatus AddPrepare(TfLiteContext* context, TfLiteNode* node) {
  MicroContext* micro_context = GetMicroContext(context);
  TF_LITE_ENSURE(context, node->user_data != nullptr);
  TF_LITE_ENSURE(context, node->builtin_data != nullptr);
  auto* data = static_cast<AddKernelData*>(node->user_data);
  const auto* add_params = static_cast<const TfLiteAddParams*>(
      node->builtin_data);

  TfLiteTensor* input1 =
      micro_context->AllocateTempInputTensor(node, kAddInputTensor1);
  TF_LITE_ENSURE(context, input1 != nullptr);
  TfLiteTensor* input2 =
      micro_context->AllocateTempInputTensor(node, kAddInputTensor2);
  TF_LITE_ENSURE(context, input2 != nullptr);
  TfLiteTensor* output =
      micro_context->AllocateTempOutputTensor(node, kAddOutputTensor);
  TF_LITE_ENSURE(context, output != nullptr);

  TF_LITE_ENSURE_EQ(context, input1->type, kTfLiteInt8);
  TF_LITE_ENSURE_EQ(context, input2->type, kTfLiteInt8);
  TF_LITE_ENSURE_EQ(context, output->type, kTfLiteInt8);
  TF_LITE_ENSURE(context, TfLiteIntArrayEqual(input1->dims, input2->dims));
  TF_LITE_ENSURE(context, TfLiteIntArrayEqual(input1->dims, output->dims));
  data->same_shape = TfLiteIntArrayEqual(input1->dims, input2->dims) &&
                     TfLiteIntArrayEqual(input1->dims, output->dims);
  data->same_scale = SameScale(input1, input2) && SameScale(input1, output);

  data->input1_bytes =
      ElementCount(input1->dims) * static_cast<int>(sizeof(int8_t));
  data->input2_bytes =
      ElementCount(input2->dims) * static_cast<int>(sizeof(int8_t));
  data->output_bytes =
      ElementCount(output->dims) * static_cast<int>(sizeof(int8_t));
  data->output_elements = ElementCount(output->dims);
  data->input1_zero_point = input1->params.zero_point;
  data->input2_zero_point = input2->params.zero_point;
  data->output_zero_point = output->params.zero_point;
  TF_LITE_ENSURE(context,
                 PopulateInt8ActivationRange(add_params->activation, output,
                                             &data->activation_min,
                                             &data->activation_max));
  data->left_shift = 20;
  const double twice_max_input_scale =
      2 * static_cast<double>(
              std::max(input1->params.scale, input2->params.scale));
  const double real_input1_multiplier =
      static_cast<double>(input1->params.scale) / twice_max_input_scale;
  const double real_input2_multiplier =
      static_cast<double>(input2->params.scale) / twice_max_input_scale;
  const double real_output_multiplier =
      twice_max_input_scale /
      ((1 << data->left_shift) * static_cast<double>(output->params.scale));
  QuantizeMultiplierSmallerThanOneExp(real_input1_multiplier,
                                      &data->input1_multiplier,
                                      &data->input1_shift);
  QuantizeMultiplierSmallerThanOneExp(real_input2_multiplier,
                                      &data->input2_multiplier,
                                      &data->input2_shift);
  QuantizeMultiplierSmallerThanOneExp(real_output_multiplier,
                                      &data->output_multiplier,
                                      &data->output_shift);
  data->can_use_reference = data->output_elements > 0;
  data->can_use_quantized = data->can_use_reference && data->same_shape;
  data->can_use_luna = data->can_use_reference && data->same_shape &&
                       data->same_scale &&
                       data->input1_zero_point == 0 &&
                       data->input2_zero_point == 0 &&
                       data->output_zero_point == 0 &&
                       data->output_elements % kVectorAddAlignment == 0;

  int shared_offset = 0;
  uintptr_t unused = 0;
  data->can_use_luna =
      data->can_use_luna &&
      AssignSharedRegion(data->input1_bytes, &shared_offset, &unused) &&
      AssignSharedRegion(data->input2_bytes, &shared_offset, &unused) &&
      AssignSharedRegion(data->output_bytes, &shared_offset, &unused);

  micro_context->DeallocateTempTfLiteTensor(input1);
  micro_context->DeallocateTempTfLiteTensor(input2);
  micro_context->DeallocateTempTfLiteTensor(output);
  return kTfLiteOk;
}

TfLiteStatus AddEval(TfLiteContext* context, TfLiteNode* node) {
  const auto* data = static_cast<const AddKernelData*>(node->user_data);
  TF_LITE_ENSURE(context, data != nullptr);

  const TfLiteEvalTensor* input1 =
      tflite::micro::GetEvalInput(context, node, kAddInputTensor1);
  const TfLiteEvalTensor* input2 =
      tflite::micro::GetEvalInput(context, node, kAddInputTensor2);
  TfLiteEvalTensor* output =
      tflite::micro::GetEvalOutput(context, node, kAddOutputTensor);
  TF_LITE_ENSURE(context, input1 != nullptr);
  TF_LITE_ENSURE(context, input2 != nullptr);
  TF_LITE_ENSURE(context, output != nullptr);

  const int8_t* input1_data = tflite::micro::GetTensorData<int8_t>(input1);
  const int8_t* input2_data = tflite::micro::GetTensorData<int8_t>(input2);
  int8_t* output_data = tflite::micro::GetTensorData<int8_t>(output);

  if (data->can_use_luna) {
    int shared_offset = 0;
    uintptr_t input1_address = 0;
    uintptr_t input2_address = 0;
    uintptr_t output_address = 0;
    const bool shared_ok =
        AssignSharedRegion(data->input1_bytes, &shared_offset,
                           &input1_address) &&
        AssignSharedRegion(data->input2_bytes, &shared_offset,
                           &input2_address) &&
        AssignSharedRegion(data->output_bytes, &shared_offset,
                           &output_address);
    TF_LITE_ENSURE(context, shared_ok);

    auto* shared_input1 = reinterpret_cast<int8_t*>(input1_address);
    auto* shared_input2 = reinterpret_cast<int8_t*>(input2_address);
    auto* shared_output = reinterpret_cast<int8_t*>(output_address);
#if defined(LUNA_NPU)
    const uint64_t profile_start = LunaReadCycle();
    std::memcpy(shared_input1, input1_data, data->input1_bytes);
    std::memcpy(shared_input2, input2_data, data->input2_bytes);

    const int32_t status =
        luna_add_i8i8o8(shared_input1, shared_input2, shared_output,
                        static_cast<uint32_t>(data->output_elements), 0);
    if (status != 0) {
      MicroPrintf("LUNA add_int8 failed: %d", static_cast<int>(status));
      return kTfLiteError;
    }
    ClampActivation(*data, shared_output);
    std::memcpy(output_data, shared_output, data->output_bytes);
    AddLunaKernelProfileSample(&g_luna_profile,
                               LunaReadCycle() - profile_start);
    ++g_luna_eval_count;
    return kTfLiteOk;
#endif
  }

  if (data->can_use_quantized) {
    const uint64_t profile_start = LunaReadCycle();
    AddInt8Quantized(*data, input1_data, input2_data, output_data);
    AddLunaKernelProfileSample(&g_quantized_profile,
                               LunaReadCycle() - profile_start);
    ++g_quantized_eval_count;
    return kTfLiteOk;
  }

  if (!data->can_use_reference) {
    return kTfLiteError;
  }
  const uint64_t profile_start = LunaReadCycle();
  AddInt8Quantized(*data, input1_data, input2_data, output_data);
  AddLunaKernelProfileSample(&g_fallback_profile,
                             LunaReadCycle() - profile_start);
  ++g_fallback_eval_count;
  return kTfLiteOk;
}

}  // namespace

TFLMRegistration Register_ADD_INT8() {
  return tflite::micro::RegisterOp(AddInit, AddPrepare, AddEval);
}

void ResetAddInt8KernelStats() {
  g_luna_eval_count = 0;
  g_quantized_eval_count = 0;
  g_fallback_eval_count = 0;
  ResetLunaKernelProfileStats(&g_luna_profile);
  ResetLunaKernelProfileStats(&g_quantized_profile);
  ResetLunaKernelProfileStats(&g_fallback_profile);
}

int AddInt8LunaEvalCount() { return g_luna_eval_count; }

int AddInt8QuantizedEvalCount() { return g_quantized_eval_count; }

int AddInt8FallbackEvalCount() { return g_fallback_eval_count; }

LunaKernelProfileStats AddInt8LunaProfile() { return g_luna_profile; }

LunaKernelProfileStats AddInt8QuantizedProfile() {
  return g_quantized_profile;
}

LunaKernelProfileStats AddInt8FallbackProfile() { return g_fallback_profile; }

}  // namespace luna
}  // namespace tflite
