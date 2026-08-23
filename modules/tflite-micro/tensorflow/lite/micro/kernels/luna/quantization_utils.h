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
#ifndef TENSORFLOW_LITE_MICRO_KERNELS_LUNA_QUANTIZATION_UTILS_H_
#define TENSORFLOW_LITE_MICRO_KERNELS_LUNA_QUANTIZATION_UTILS_H_

#include <algorithm>
#include <cstdint>
#include <limits>

namespace tflite {
namespace luna {

inline int64_t DivideByPOTTruncTowardZero(int64_t x, int exponent) {
  if (x >= 0) {
    return x >> exponent;
  }

  return -((-x) >> exponent);
}

inline int32_t SaturatingRoundingDoublingHighMul(int32_t a, int32_t b) {
  const bool overflow = a == b && a == std::numeric_limits<int32_t>::min();
  const int64_t ab = static_cast<int64_t>(a) * static_cast<int64_t>(b);
  const int64_t nudge =
      ab >= 0 ? (static_cast<int64_t>(1) << 30)
              : (static_cast<int64_t>(1) - (static_cast<int64_t>(1) << 30));
  const int32_t result =
      static_cast<int32_t>(DivideByPOTTruncTowardZero(ab + nudge, 31));
  return overflow ? std::numeric_limits<int32_t>::max() : result;
}

inline int32_t RoundingDivideByPOT(int32_t x, int exponent) {
  if (exponent <= 0) {
    return x;
  }
  const int32_t mask = (static_cast<int32_t>(1) << exponent) - 1;
  const int32_t remainder = x & mask;
  const int32_t threshold = (mask >> 1) + (x < 0 ? 1 : 0);
  return (x >> exponent) + (remainder > threshold ? 1 : 0);
}

inline int32_t MultiplyByQuantizedMultiplier(int32_t x,
                                             int32_t quantized_multiplier,
                                             int shift) {
  const int left_shift = shift > 0 ? shift : 0;
  const int right_shift = shift > 0 ? 0 : -shift;
  int32_t clamped_shifted = x;
  if (left_shift != 0) {
    const int64_t shifted = static_cast<int64_t>(x) *
                            (static_cast<int64_t>(1) << left_shift);
    clamped_shifted = static_cast<int32_t>(std::max<int64_t>(
        std::numeric_limits<int32_t>::min(),
        std::min<int64_t>(std::numeric_limits<int32_t>::max(), shifted)));
  }
  return RoundingDivideByPOT(
      SaturatingRoundingDoublingHighMul(clamped_shifted, quantized_multiplier),
      right_shift);
}

inline int32_t MultiplyByQuantizedMultiplier(int64_t x,
                                             int32_t quantized_multiplier,
                                             int shift) {
  const int32_t reduced_multiplier =
      quantized_multiplier < 0x7FFF0000
          ? ((quantized_multiplier + (1 << 15)) >> 16)
          : 0x7FFF;
  const int total_shift = 15 - shift;
  const int64_t round =
      total_shift > 0 ? (static_cast<int64_t>(1) << (total_shift - 1)) : 0;
  const int64_t result =
      total_shift > 0
          ? (x * static_cast<int64_t>(reduced_multiplier) + round) >>
                total_shift
          : x * static_cast<int64_t>(reduced_multiplier)
                << static_cast<unsigned>(-total_shift);
  return static_cast<int32_t>(std::max<int64_t>(
      std::numeric_limits<int32_t>::min(),
      std::min<int64_t>(std::numeric_limits<int32_t>::max(), result)));
}

inline int32_t MultiplyByQuantizedMultiplierSmallerThanOneExp(
    int32_t x, int32_t quantized_multiplier, int shift) {
  return MultiplyByQuantizedMultiplier(x, quantized_multiplier, shift);
}

inline bool IsIdentityQuantization(int32_t multiplier, int shift) {
  return multiplier == (static_cast<int32_t>(1) << 30) && shift == 1;
}

}  // namespace luna
}  // namespace tflite

#endif  // TENSORFLOW_LITE_MICRO_KERNELS_LUNA_QUANTIZATION_UTILS_H_
