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
#ifndef TENSORFLOW_LITE_MICRO_KERNELS_LUNA_ACTIVATION_UTILS_H_
#define TENSORFLOW_LITE_MICRO_KERNELS_LUNA_ACTIVATION_UTILS_H_

#include <algorithm>
#include <cstdint>
#include <limits>

#include "tensorflow/lite/c/builtin_op_data.h"
#include "tensorflow/lite/c/common.h"

namespace tflite {
namespace luna {

inline int32_t RoundToInt32(float value) {
  return static_cast<int32_t>(value >= 0.0f ? value + 0.5f : value - 0.5f);
}

inline bool QuantizeActivationValue(const TfLiteTensor* output, float value,
                                    int32_t* quantized) {
  if (output == nullptr || quantized == nullptr || output->params.scale <= 0.0f) {
    return false;
  }

  const float scaled = value / output->params.scale;
  if (scaled < static_cast<float>(std::numeric_limits<int32_t>::min()) ||
      scaled > static_cast<float>(std::numeric_limits<int32_t>::max())) {
    return false;
  }

  *quantized = output->params.zero_point + RoundToInt32(scaled);
  return true;
}

inline bool PopulateInt8ActivationRange(TfLiteFusedActivation activation,
                                        const TfLiteTensor* output,
                                        int32_t* activation_min,
                                        int32_t* activation_max) {
  if (output == nullptr || output->type != kTfLiteInt8 ||
      activation_min == nullptr || activation_max == nullptr) {
    return false;
  }

  constexpr int32_t kMin = std::numeric_limits<int8_t>::min();
  constexpr int32_t kMax = std::numeric_limits<int8_t>::max();
  int32_t quantized = 0;
  switch (activation) {
    case kTfLiteActNone:
      *activation_min = kMin;
      *activation_max = kMax;
      return true;
    case kTfLiteActRelu:
      if (!QuantizeActivationValue(output, 0.0f, &quantized)) {
        return false;
      }
      *activation_min = std::max(kMin, quantized);
      *activation_max = kMax;
      return true;
    case kTfLiteActRelu6:
      if (!QuantizeActivationValue(output, 0.0f, &quantized)) {
        return false;
      }
      *activation_min = std::max(kMin, quantized);
      if (!QuantizeActivationValue(output, 6.0f, &quantized)) {
        return false;
      }
      *activation_max = std::min(kMax, quantized);
      return *activation_min <= *activation_max;
    case kTfLiteActReluN1To1:
      if (!QuantizeActivationValue(output, -1.0f, &quantized)) {
        return false;
      }
      *activation_min = std::max(kMin, quantized);
      if (!QuantizeActivationValue(output, 1.0f, &quantized)) {
        return false;
      }
      *activation_max = std::min(kMax, quantized);
      return *activation_min <= *activation_max;
    default:
      return false;
  }
}

}  // namespace luna
}  // namespace tflite

#endif  // TENSORFLOW_LITE_MICRO_KERNELS_LUNA_ACTIVATION_UTILS_H_
