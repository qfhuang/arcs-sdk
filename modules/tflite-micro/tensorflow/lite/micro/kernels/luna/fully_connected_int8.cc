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
#include "tensorflow/lite/micro/kernels/luna/fully_connected_int8.h"

#include <algorithm>
#include <cstddef>

#include "tensorflow/lite/micro/kernels/luna/memory_config.h"
#include "tensorflow/lite/micro/kernels/luna/quantization_utils.h"

#if defined(LUNA_NPU)
extern "C" int32_t luna_split_mat_mul_bias_i8i8i32o8(
    const int8_t* src1, const int8_t* src2, const int32_t* bias, int8_t* dst,
    uint32_t row, uint32_t col, uint32_t col2, uint32_t shift);
extern "C" int32_t luna_split_mat_mul_bias_i8i8i32o32(
    const int8_t* src1, const int8_t* src2, const int32_t* bias, int32_t* dst,
    uint32_t row, uint32_t col, uint32_t col2, uint32_t shift);
extern "C" int32_t luna_split_mat_mul_i8i8o8(const int8_t* src1,
                                             const int8_t* src2, int8_t* dst,
                                             uint32_t row, uint32_t col,
                                             uint32_t col2, uint32_t shift);
extern "C" int32_t luna_split_mat_mul_i8i8o32(const int8_t* src1,
                                              const int8_t* src2, int32_t* dst,
                                              uint32_t row, uint32_t col,
                                              uint32_t col2, uint32_t shift);
#endif

namespace tflite {
namespace luna {
namespace {

LunaKernelInternalProfile g_internal_profile;

bool IsValidShape(int batches, int accum_depth, int output_depth) {
  return batches > 0 && accum_depth > 0 && output_depth > 0;
}

int AlignUp16(int value) { return (value + 15) & ~15; }

bool IsInLunaSharedMemory(const void* data, int bytes) {
  if (data == nullptr || bytes < 0) {
    return false;
  }
  const uintptr_t begin = reinterpret_cast<uintptr_t>(data);
  const uintptr_t end = begin + static_cast<uintptr_t>(bytes);
  return begin >= kLunaWorkspaceBase &&
         end <= kLunaWorkspaceBase + kLunaWorkspaceBytes && end >= begin;
}

int8_t ClampToInt8(int32_t value) {
  value = std::max(value, static_cast<int32_t>(-128));
  value = std::min(value, static_cast<int32_t>(127));
  return static_cast<int8_t>(value);
}

int32_t ApplyRightShift(int32_t value, int32_t shift) {
  if (shift <= 0) {
    return value;
  }
  return value >> shift;
}

void ClampActivation(const FullyConnectedInt8Params& params, int8_t* data,
                     int size) {
  for (int i = 0; i < size; ++i) {
    int32_t value = data[i];
    value = std::max(value, params.activation_min);
    value = std::min(value, params.activation_max);
    data[i] = static_cast<int8_t>(value);
  }
}

void TransposeInputForLuna(const int8_t* input_data, int batches,
                           int accum_depth, int8_t* transposed_input) {
  for (int batch = 0; batch < batches; ++batch) {
    for (int depth = 0; depth < accum_depth; ++depth) {
      transposed_input[depth * batches + batch] =
          input_data[batch * accum_depth + depth];
    }
  }
}

void TransposeOutputFromLuna(const int8_t* transposed_output, int batches,
                             int output_depth, int8_t* output_data) {
  for (int out_c = 0; out_c < output_depth; ++out_c) {
    for (int batch = 0; batch < batches; ++batch) {
      output_data[batch * output_depth + out_c] =
          transposed_output[out_c * batches + batch];
    }
  }
}

void RequantizeOutputFromLuna(const int32_t* transposed_accumulator,
                              const int8_t* filter_data,
                              const int32_t* output_multiplier,
                              const int* output_shift,
                              const FullyConnectedInt8Params& params,
                              int batches, int accum_depth, int output_depth,
                              int8_t* output_data) {
  for (int out_c = 0; out_c < output_depth; ++out_c) {
    int32_t filter_row_sum = 0;
    if (params.input_zero_point != 0) {
      for (int depth = 0; depth < accum_depth; ++depth) {
        filter_row_sum += filter_data[out_c * accum_depth + depth];
      }
    }
    for (int batch = 0; batch < batches; ++batch) {
      int32_t accumulator = transposed_accumulator[out_c * batches + batch];
      accumulator -= params.input_zero_point * filter_row_sum;
      int32_t value = MultiplyByQuantizedMultiplier(
          accumulator, output_multiplier[out_c], output_shift[out_c]);
      value += params.output_zero_point;
      value = std::max(value, params.activation_min);
      value = std::min(value, params.activation_max);
      output_data[batch * output_depth + out_c] = ClampToInt8(value);
    }
  }
}

}  // namespace

bool IsFullyConnectedInt8SupportedByLuna(
    const FullyConnectedInt8Params& params, int batches, int accum_depth,
    int output_depth) {
  if (!IsValidShape(batches, accum_depth, output_depth)) {
    return false;
  }

  if (params.activation_min < -128 || params.activation_max > 127 ||
      params.activation_min > params.activation_max) {
    return false;
  }

  return params.input_zero_point == 0 && params.filter_zero_point == 0 &&
         params.output_zero_point == 0 && params.output_right_shift >= 0 &&
         params.output_right_shift <= 31;
}

bool IsFullyConnectedInt8RequantizedSupportedByLuna(
    const FullyConnectedInt8Params& params, int batches, int accum_depth,
    int output_depth) {
  if (!IsValidShape(batches, accum_depth, output_depth)) {
    return false;
  }

  if (params.activation_min < -128 || params.activation_max > 127 ||
      params.activation_min > params.activation_max) {
    return false;
  }

  return params.filter_zero_point == 0;
}

int FullyConnectedInt8RequantizedScratchBytes(int batches, int accum_depth,
                                              int output_depth) {
  if (!IsValidShape(batches, accum_depth, output_depth)) {
    return 0;
  }

  const int transposed_input_scratch_bytes =
      AlignUp16(accum_depth * batches);
  const int transposed_accumulator_bytes =
      output_depth * batches * static_cast<int>(sizeof(int32_t));
  return transposed_input_scratch_bytes + transposed_accumulator_bytes;
}

void PackFullyConnectedInt8FilterForLuna(const int8_t* filter_data,
                                         int accum_depth, int output_depth,
                                         int8_t* packed_filter_data) {
  for (int out_c = 0; out_c < output_depth; ++out_c) {
    for (int depth = 0; depth < accum_depth; ++depth) {
      packed_filter_data[depth * output_depth + out_c] =
          filter_data[out_c * accum_depth + depth];
    }
  }
}

void FullyConnectedInt8Reference(const FullyConnectedInt8Params& params,
                                 const int8_t* input_data,
                                 const int8_t* filter_data,
                                 const int32_t* bias_data, int batches,
                                 int accum_depth, int output_depth,
                                 int8_t* output_data) {
  for (int batch = 0; batch < batches; ++batch) {
    for (int out_c = 0; out_c < output_depth; ++out_c) {
      int32_t acc = bias_data == nullptr ? 0 : bias_data[out_c];
      for (int depth = 0; depth < accum_depth; ++depth) {
        const int32_t input_value =
            input_data[batch * accum_depth + depth] - params.input_zero_point;
        const int32_t filter_value =
            filter_data[out_c * accum_depth + depth] - params.filter_zero_point;
        acc += input_value * filter_value;
      }

      acc = ApplyRightShift(acc, params.output_right_shift);
      acc += params.output_zero_point;
      acc = std::max(acc, params.activation_min);
      acc = std::min(acc, params.activation_max);
      output_data[batch * output_depth + out_c] = ClampToInt8(acc);
    }
  }
}

FullyConnectedInt8Status FullyConnectedInt8(
    const FullyConnectedInt8Params& params, const int8_t* input_data,
    const int8_t* filter_data, const int32_t* bias_data, int batches,
    int accum_depth, int output_depth, int8_t* output_data,
    int8_t* filter_scratch, int filter_scratch_size) {
  if (input_data == nullptr || filter_data == nullptr || output_data == nullptr ||
      !IsValidShape(batches, accum_depth, output_depth)) {
    return kFullyConnectedInt8InvalidArgument;
  }

  const int transposed_input_bytes = accum_depth * batches;
  const int transposed_input_scratch_bytes = AlignUp16(transposed_input_bytes);
  const int transposed_output_bytes = output_depth * batches;
  const int required_scratch_bytes =
      transposed_input_scratch_bytes + transposed_output_bytes;
  const int input_bytes = batches * accum_depth;
  const int filter_bytes = accum_depth * output_depth;
  const int output_bytes = batches * output_depth;
  const int bias_bytes = output_depth * static_cast<int>(sizeof(int32_t));
  const bool luna_buffers_accessible =
      IsInLunaSharedMemory(input_data, input_bytes) &&
      IsInLunaSharedMemory(filter_data, filter_bytes) &&
      IsInLunaSharedMemory(output_data, output_bytes) &&
      IsInLunaSharedMemory(filter_scratch, required_scratch_bytes) &&
      (bias_data == nullptr || IsInLunaSharedMemory(bias_data, bias_bytes));
  const bool can_use_luna =
      IsFullyConnectedInt8SupportedByLuna(params, batches, accum_depth,
                                          output_depth) &&
      filter_scratch != nullptr &&
      filter_scratch_size >= required_scratch_bytes && luna_buffers_accessible;

#if defined(LUNA_NPU)
  if (can_use_luna) {
    int8_t* transposed_input = filter_scratch;
    int8_t* transposed_output =
        filter_scratch + transposed_input_scratch_bytes;
    uint64_t phase_start = LunaReadCycle();
    TransposeInputForLuna(input_data, batches, accum_depth, transposed_input);
    AddLunaKernelProfileSample(&g_internal_profile.input_transform,
                               LunaReadCycle() - phase_start);

    phase_start = LunaReadCycle();
    const uint32_t shift = static_cast<uint32_t>(params.output_right_shift);
    AddLunaKernelProfileSample(&g_internal_profile.command_config,
                               LunaReadCycle() - phase_start);

    phase_start = LunaReadCycle();
    const int32_t status =
        bias_data == nullptr
            ? luna_split_mat_mul_i8i8o8(filter_data, transposed_input,
                                        transposed_output,
                                        static_cast<uint32_t>(output_depth),
                                        static_cast<uint32_t>(accum_depth),
                                        static_cast<uint32_t>(batches), shift)
            : luna_split_mat_mul_bias_i8i8i32o8(
                  filter_data, transposed_input, bias_data, transposed_output,
                  static_cast<uint32_t>(output_depth),
                  static_cast<uint32_t>(accum_depth),
                  static_cast<uint32_t>(batches), shift);
    AddLunaKernelProfileSample(&g_internal_profile.hardware_call,
                               LunaReadCycle() - phase_start);

    if (status != 0) {
      return kFullyConnectedInt8LunaError;
    }
    phase_start = LunaReadCycle();
    TransposeOutputFromLuna(transposed_output, batches, output_depth,
                            output_data);
    AddLunaKernelProfileSample(&g_internal_profile.output_transform,
                               LunaReadCycle() - phase_start);

    phase_start = LunaReadCycle();
    ClampActivation(params, output_data, batches * output_depth);
    AddLunaKernelProfileSample(&g_internal_profile.activation,
                               LunaReadCycle() - phase_start);
    return kFullyConnectedInt8Ok;
  }
#endif

  FullyConnectedInt8Reference(params, input_data, filter_data, bias_data,
                              batches, accum_depth, output_depth, output_data);
  return kFullyConnectedInt8Fallback;
}

FullyConnectedInt8Status FullyConnectedInt8Requantized(
    const FullyConnectedInt8Params& params, const int8_t* input_data,
    const int8_t* filter_data, const int32_t* bias_data,
    const int32_t* output_multiplier, const int* output_shift, int batches,
    int accum_depth, int output_depth, int8_t* output_data,
    int8_t* scratch_data, int scratch_size) {
  if (input_data == nullptr || filter_data == nullptr ||
      output_multiplier == nullptr || output_shift == nullptr ||
      output_data == nullptr ||
      !IsValidShape(batches, accum_depth, output_depth)) {
    return kFullyConnectedInt8InvalidArgument;
  }

  const int required_scratch_bytes =
      FullyConnectedInt8RequantizedScratchBytes(batches, accum_depth,
                                                output_depth);
  const int transposed_input_scratch_bytes = AlignUp16(accum_depth * batches);
  const int input_bytes = batches * accum_depth;
  const int filter_bytes = accum_depth * output_depth;
  const int bias_bytes = output_depth * static_cast<int>(sizeof(int32_t));
  const bool luna_buffers_accessible =
      IsInLunaSharedMemory(input_data, input_bytes) &&
      IsInLunaSharedMemory(filter_data, filter_bytes) &&
      IsInLunaSharedMemory(scratch_data, required_scratch_bytes) &&
      (bias_data == nullptr || IsInLunaSharedMemory(bias_data, bias_bytes));
  const bool can_use_luna =
      IsFullyConnectedInt8RequantizedSupportedByLuna(
          params, batches, accum_depth, output_depth) &&
      scratch_data != nullptr && scratch_size >= required_scratch_bytes &&
      luna_buffers_accessible;

#if defined(LUNA_NPU)
  if (can_use_luna) {
    int8_t* transposed_input = scratch_data;
    int32_t* transposed_accumulator = reinterpret_cast<int32_t*>(
        scratch_data + transposed_input_scratch_bytes);

    uint64_t phase_start = LunaReadCycle();
    TransposeInputForLuna(input_data, batches, accum_depth, transposed_input);
    AddLunaKernelProfileSample(&g_internal_profile.input_transform,
                               LunaReadCycle() - phase_start);

    phase_start = LunaReadCycle();
    const uint32_t shift = 0;
    AddLunaKernelProfileSample(&g_internal_profile.command_config,
                               LunaReadCycle() - phase_start);

    phase_start = LunaReadCycle();
    const int32_t status =
        bias_data == nullptr
            ? luna_split_mat_mul_i8i8o32(
                  filter_data, transposed_input, transposed_accumulator,
                  static_cast<uint32_t>(output_depth),
                  static_cast<uint32_t>(accum_depth),
                  static_cast<uint32_t>(batches), shift)
            : luna_split_mat_mul_bias_i8i8i32o32(
                  filter_data, transposed_input, bias_data,
                  transposed_accumulator,
                  static_cast<uint32_t>(output_depth),
                  static_cast<uint32_t>(accum_depth),
                  static_cast<uint32_t>(batches), shift);
    AddLunaKernelProfileSample(&g_internal_profile.hardware_call,
                               LunaReadCycle() - phase_start);

    if (status != 0) {
      return kFullyConnectedInt8LunaError;
    }

    phase_start = LunaReadCycle();
    RequantizeOutputFromLuna(transposed_accumulator, filter_data,
                             output_multiplier, output_shift, params, batches,
                             accum_depth, output_depth, output_data);
    AddLunaKernelProfileSample(&g_internal_profile.output_transform,
                               LunaReadCycle() - phase_start);
    return kFullyConnectedInt8Ok;
  }
#endif

  return kFullyConnectedInt8Fallback;
}

void ResetFullyConnectedInt8InternalProfile() {
  ResetLunaKernelInternalProfile(&g_internal_profile);
}

LunaKernelInternalProfile FullyConnectedInt8InternalProfile() {
  return g_internal_profile;
}

}  // namespace luna
}  // namespace tflite
