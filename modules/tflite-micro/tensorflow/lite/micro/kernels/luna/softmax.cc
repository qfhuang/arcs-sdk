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
#include "tensorflow/lite/micro/kernels/luna/softmax.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>

#include "tensorflow/lite/c/builtin_op_data.h"
#include "tensorflow/lite/c/common.h"
#include "tensorflow/lite/kernels/internal/compatibility.h"
#include "tensorflow/lite/micro/kernels/kernel_util.h"
#include "tensorflow/lite/micro/micro_context.h"
#include "tensorflow/lite/micro/micro_log.h"

namespace tflite {
namespace luna {
namespace {

constexpr int kSoftmaxInputTensor = 0;
constexpr int kSoftmaxOutputTensor = 0;

struct SoftmaxKernelData {
  float beta;
  float input_scale;
  float output_scale;
  int32_t input_zero_point;
  int32_t output_zero_point;
  int outer_size;
  int depth;
  bool can_use_reference;
};

LunaKernelProfileStats g_fallback_profile;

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

bool SameShape(const TfLiteIntArray* lhs, const TfLiteIntArray* rhs) {
  if (lhs == nullptr || rhs == nullptr || lhs->size != rhs->size) {
    return false;
  }
  for (int i = 0; i < lhs->size; ++i) {
    if (lhs->data[i] != rhs->data[i]) {
      return false;
    }
  }
  return true;
}

int8_t QuantizeProbability(float probability, float output_scale,
                           int32_t output_zero_point) {
  const int32_t value =
      static_cast<int32_t>(std::round(probability / output_scale)) +
      output_zero_point;
  return static_cast<int8_t>(
      std::max<int32_t>(std::numeric_limits<int8_t>::min(),
                        std::min<int32_t>(std::numeric_limits<int8_t>::max(),
                                          value)));
}

void SoftmaxInt8Reference(const SoftmaxKernelData& data,
                          const int8_t* input_data, int8_t* output_data) {
  for (int row = 0; row < data.outer_size; ++row) {
    const int row_offset = row * data.depth;
    float max_value = -std::numeric_limits<float>::infinity();
    for (int channel = 0; channel < data.depth; ++channel) {
      const float value =
          data.beta * data.input_scale *
          (static_cast<int32_t>(input_data[row_offset + channel]) -
           data.input_zero_point);
      max_value = std::max(max_value, value);
    }

    float sum = 0.0f;
    for (int channel = 0; channel < data.depth; ++channel) {
      const float value =
          data.beta * data.input_scale *
          (static_cast<int32_t>(input_data[row_offset + channel]) -
           data.input_zero_point);
      sum += std::exp(value - max_value);
    }

    for (int channel = 0; channel < data.depth; ++channel) {
      const float value =
          data.beta * data.input_scale *
          (static_cast<int32_t>(input_data[row_offset + channel]) -
           data.input_zero_point);
      const float probability = std::exp(value - max_value) / sum;
      output_data[row_offset + channel] =
          QuantizeProbability(probability, data.output_scale,
                              data.output_zero_point);
    }
  }
}

void* SoftmaxInit(TfLiteContext* context, const char*, size_t) {
  TFLITE_DCHECK(context->AllocatePersistentBuffer != nullptr);
  void* buffer =
      context->AllocatePersistentBuffer(context, sizeof(SoftmaxKernelData));
  if (buffer != nullptr) {
    std::memset(buffer, 0, sizeof(SoftmaxKernelData));
  }
  return buffer;
}

TfLiteStatus SoftmaxPrepare(TfLiteContext* context, TfLiteNode* node) {
  MicroContext* micro_context = GetMicroContext(context);
  TF_LITE_ENSURE(context, node->user_data != nullptr);
  TF_LITE_ENSURE(context, node->builtin_data != nullptr);
  auto* data = static_cast<SoftmaxKernelData*>(node->user_data);
  const auto* softmax_params =
      static_cast<const TfLiteSoftmaxParams*>(node->builtin_data);

  TfLiteTensor* input =
      micro_context->AllocateTempInputTensor(node, kSoftmaxInputTensor);
  TF_LITE_ENSURE(context, input != nullptr);
  TfLiteTensor* output =
      micro_context->AllocateTempOutputTensor(node, kSoftmaxOutputTensor);
  TF_LITE_ENSURE(context, output != nullptr);

  TF_LITE_ENSURE_EQ(context, input->type, kTfLiteInt8);
  TF_LITE_ENSURE_EQ(context, output->type, kTfLiteInt8);
  TF_LITE_ENSURE(context, input->dims != nullptr);
  TF_LITE_ENSURE(context, input->dims->size >= 1);
  TF_LITE_ENSURE(context, SameShape(input->dims, output->dims));
  TF_LITE_ENSURE(context, input->params.scale > 0.0f);
  TF_LITE_ENSURE(context, output->params.scale > 0.0f);

  const int elements = ElementCount(input->dims);
  data->depth = input->dims->data[input->dims->size - 1];
  TF_LITE_ENSURE(context, data->depth > 0);
  TF_LITE_ENSURE_EQ(context, elements % data->depth, 0);
  data->outer_size = elements / data->depth;
  data->beta = softmax_params->beta;
  data->input_scale = input->params.scale;
  data->output_scale = output->params.scale;
  data->input_zero_point = input->params.zero_point;
  data->output_zero_point = output->params.zero_point;
  data->can_use_reference = data->outer_size > 0;

  micro_context->DeallocateTempTfLiteTensor(input);
  micro_context->DeallocateTempTfLiteTensor(output);
  return kTfLiteOk;
}

TfLiteStatus SoftmaxEval(TfLiteContext* context, TfLiteNode* node) {
  const auto* data = static_cast<const SoftmaxKernelData*>(node->user_data);
  TF_LITE_ENSURE(context, data != nullptr);
  TF_LITE_ENSURE(context, data->can_use_reference);

  const TfLiteEvalTensor* input =
      tflite::micro::GetEvalInput(context, node, kSoftmaxInputTensor);
  TfLiteEvalTensor* output =
      tflite::micro::GetEvalOutput(context, node, kSoftmaxOutputTensor);
  TF_LITE_ENSURE(context, input != nullptr);
  TF_LITE_ENSURE(context, output != nullptr);

  const int8_t* input_data = tflite::micro::GetTensorData<int8_t>(input);
  int8_t* output_data = tflite::micro::GetTensorData<int8_t>(output);
  const uint64_t profile_start = LunaReadCycle();
  SoftmaxInt8Reference(*data, input_data, output_data);
  AddLunaKernelProfileSample(&g_fallback_profile,
                             LunaReadCycle() - profile_start);
  return kTfLiteOk;
}

}  // namespace

TFLMRegistration Register_SOFTMAX_INT8() {
  return tflite::micro::RegisterOp(SoftmaxInit, SoftmaxPrepare, SoftmaxEval);
}

void ResetSoftmaxInt8KernelStats() {
  ResetLunaKernelProfileStats(&g_fallback_profile);
}

int SoftmaxInt8FallbackEvalCount() { return g_fallback_profile.eval_count; }

LunaKernelProfileStats SoftmaxInt8FallbackProfile() {
  return g_fallback_profile;
}

}  // namespace luna
}  // namespace tflite
