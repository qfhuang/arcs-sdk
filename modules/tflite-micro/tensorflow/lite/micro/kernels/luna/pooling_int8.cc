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
#include "tensorflow/lite/micro/kernels/luna/pooling_int8.h"

#include <algorithm>
#include <cstddef>
#include <cstring>

#include "tensorflow/lite/micro/kernels/luna/memory_config.h"

#if defined(LUNA_NPU)
extern "C" {
#include "luna/luna_cnn_math.h"
#include "luna/luna_cnn_tools.h"
}
#ifdef bool
#undef bool
#endif
#endif

namespace tflite {
namespace luna {
namespace {

LunaKernelInternalProfile g_max_pool_internal_profile;
LunaKernelInternalProfile g_average_pool_internal_profile;

int AlignUp(int value, int alignment) {
  return (value + alignment - 1) & ~(alignment - 1);
}

bool IsInLunaSharedMemory(const void* data, int bytes) {
  if (data == nullptr || bytes < 0) {
    return false;
  }
  const uintptr_t begin = reinterpret_cast<uintptr_t>(data);
  const uintptr_t end = begin + static_cast<uintptr_t>(bytes);
  return begin >= kLunaWorkspaceBase &&
         end <= kLunaWorkspaceBase + kLunaWorkspaceBytes && end >= begin;
}

bool IsValidShape(const PoolingInt8Params& params) {
  if (params.batches <= 0 || params.input_height <= 0 ||
      params.input_width <= 0 || params.depth <= 0 ||
      params.filter_height <= 0 || params.filter_width <= 0 ||
      params.output_height <= 0 || params.output_width <= 0 ||
      params.stride_height <= 0 || params.stride_width <= 0 ||
      params.pad_height < 0 || params.pad_width < 0) {
    return false;
  }

  if (params.type != kPoolingInt8Max &&
      params.type != kPoolingInt8Average) {
    return false;
  }

  const int expected_output_height =
      (params.input_height + 2 * params.pad_height - params.filter_height) /
          params.stride_height +
      1;
  const int expected_output_width =
      (params.input_width + 2 * params.pad_width - params.filter_width) /
          params.stride_width +
      1;
  return expected_output_height == params.output_height &&
         expected_output_width == params.output_width;
}

int InputSize(const PoolingInt8Params& params) {
  return params.batches * params.input_height * params.input_width *
         params.depth;
}

int OutputSize(const PoolingInt8Params& params) {
  return params.batches * params.output_height * params.output_width *
         params.depth;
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

int8_t* AlignPtr(int8_t* base, int offset, int alignment) {
  return base + AlignUp(offset, alignment);
}

void ClampActivation(const PoolingInt8Params& params, int8_t* data, int size) {
  for (int i = 0; i < size; ++i) {
    int32_t value = data[i];
    value = std::max(value, params.activation_min);
    value = std::min(value, params.activation_max);
    data[i] = static_cast<int8_t>(value);
  }
}

void TransposeInputNhwcToChw(const PoolingInt8Params& params,
                             const int8_t* input_data, int8_t* input_chw) {
  for (int channel = 0; channel < params.depth; ++channel) {
    for (int height = 0; height < params.input_height; ++height) {
      for (int width = 0; width < params.input_width; ++width) {
        const int nhwc_offset =
            ((height * params.input_width + width) * params.depth) + channel;
        const int chw_offset =
            (channel * params.input_height + height) * params.input_width +
            width;
        input_chw[chw_offset] = input_data[nhwc_offset];
      }
    }
  }
}

void TransposeOutputChwToNhwc(const PoolingInt8Params& params,
                              const int8_t* output_chw, int8_t* output_data) {
  for (int channel = 0; channel < params.depth; ++channel) {
    for (int height = 0; height < params.output_height; ++height) {
      for (int width = 0; width < params.output_width; ++width) {
        const int chw_offset =
            (channel * params.output_height + height) * params.output_width +
            width;
        const int nhwc_offset =
            ((height * params.output_width + width) * params.depth) + channel;
        output_data[nhwc_offset] = output_chw[chw_offset];
      }
    }
  }
}

}  // namespace

bool IsPoolingInt8SupportedByLuna(const PoolingInt8Params& params) {
  if (!IsValidShape(params)) {
    return false;
  }

  if (params.activation_min < -128 || params.activation_max > 127 ||
      params.activation_min > params.activation_max) {
    return false;
  }

  return params.batches == 1 && params.filter_height == 2 &&
         params.filter_width == 2 && params.stride_height == 2 &&
         params.stride_width == 2 && params.pad_height == 0 &&
         params.pad_width == 0 && params.input_zero_point == 0 &&
         params.output_zero_point == 0 &&
         ((params.type == kPoolingInt8Max && params.output_right_shift == 0) ||
          (params.type == kPoolingInt8Average &&
           params.output_right_shift == 2));
}

int PoolingInt8ScratchBytes(const PoolingInt8Params& params) {
  if (!IsValidShape(params)) {
    return 0;
  }

  int offset = 0;
  offset = AlignUp(offset, 16) + InputSize(params);
  offset = AlignUp(offset, 16) + OutputSize(params);
  return AlignUp(offset, 16);
}

void PoolingInt8Reference(const PoolingInt8Params& params,
                          const int8_t* input_data, int8_t* output_data) {
  for (int batch = 0; batch < params.batches; ++batch) {
    for (int out_y = 0; out_y < params.output_height; ++out_y) {
      for (int out_x = 0; out_x < params.output_width; ++out_x) {
        for (int channel = 0; channel < params.depth; ++channel) {
          int32_t acc = params.type == kPoolingInt8Max ? -128 : 0;
          for (int filter_y = 0; filter_y < params.filter_height;
               ++filter_y) {
            const int in_y =
                out_y * params.stride_height + filter_y - params.pad_height;
            if (in_y < 0 || in_y >= params.input_height) {
              continue;
            }
            for (int filter_x = 0; filter_x < params.filter_width;
                 ++filter_x) {
              const int in_x =
                  out_x * params.stride_width + filter_x - params.pad_width;
              if (in_x < 0 || in_x >= params.input_width) {
                continue;
              }
              const int input_offset =
                  ((batch * params.input_height + in_y) * params.input_width +
                   in_x) *
                      params.depth +
                  channel;
              const int32_t input_value =
                  input_data[input_offset] - params.input_zero_point;
              if (params.type == kPoolingInt8Average) {
                acc += input_value;
              } else {
                acc = std::max(acc, input_value);
              }
            }
          }

          if (params.type == kPoolingInt8Average) {
            acc = ApplyRightShift(acc, params.output_right_shift);
          }
          acc += params.output_zero_point;
          acc = std::max(acc, params.activation_min);
          acc = std::min(acc, params.activation_max);
          const int output_offset =
              ((batch * params.output_height + out_y) * params.output_width +
               out_x) *
                  params.depth +
              channel;
          output_data[output_offset] = ClampToInt8(acc);
        }
      }
    }
  }
}

PoolingInt8Status PoolingInt8(const PoolingInt8Params& params,
                              const int8_t* input_data, int8_t* output_data,
                              int8_t* scratch_data, int scratch_size) {
  if (input_data == nullptr || output_data == nullptr ||
      !IsValidShape(params)) {
    return kPoolingInt8InvalidArgument;
  }

  const int required_scratch_bytes = PoolingInt8ScratchBytes(params);
  const bool luna_buffers_accessible =
      scratch_data != nullptr && scratch_size >= required_scratch_bytes &&
      IsInLunaSharedMemory(scratch_data, required_scratch_bytes);
  const bool can_use_luna =
      IsPoolingInt8SupportedByLuna(params) && luna_buffers_accessible;

#if defined(LUNA_NPU)
  if (can_use_luna) {
    int offset = 0;
    int8_t* input_chw = AlignPtr(scratch_data, offset, 16);
    offset = static_cast<int>(input_chw - scratch_data) + InputSize(params);
    int8_t* output_chw = AlignPtr(scratch_data, offset, 16);

    LunaKernelInternalProfile* internal_profile =
        params.type == kPoolingInt8Max ? &g_max_pool_internal_profile
                                       : &g_average_pool_internal_profile;

    uint64_t phase_start = LunaReadCycle();
    TransposeInputNhwcToChw(params, input_data, input_chw);
    AddLunaKernelProfileSample(&internal_profile->input_transform,
                               LunaReadCycle() - phase_start);

    phase_start = LunaReadCycle();
    std::memset(output_chw, 0, OutputSize(params));
    AddLunaKernelProfileSample(&internal_profile->scratch_clear,
                               LunaReadCycle() - phase_start);

    phase_start = LunaReadCycle();
    conv_struct_t conv;
    std::memset(&conv, 0, sizeof(conv));
    conv.input_c = static_cast<uint32_t>(params.depth);
    conv.input_h = static_cast<uint32_t>(params.input_height);
    conv.input_w = static_cast<uint32_t>(params.input_width);
    conv.output_c = static_cast<uint32_t>(params.depth);
    conv.output_h = static_cast<uint32_t>(params.output_height);
    conv.output_w = static_cast<uint32_t>(params.output_width);
    conv.weight_h = static_cast<uint8_t>(params.filter_height);
    conv.weight_w = static_cast<uint8_t>(params.filter_width);
    conv.stride_h = static_cast<uint8_t>(params.stride_height);
    conv.stride_w = static_cast<uint8_t>(params.stride_width);
    conv.padding_h_up = static_cast<uint8_t>(params.pad_height);
    conv.padding_h_down = static_cast<uint8_t>(params.pad_height);
    conv.padding_w_left = static_cast<uint8_t>(params.pad_width);
    conv.padding_w_right = static_cast<uint8_t>(params.pad_width);
    conv.activation_type = NO_ACTIVE;
    conv.positive_shift_type = ShiftType_FloorX05;
    conv.negative_shift_type = ShiftType_FloorX05;
    conv.positive_shift_value =
        static_cast<uint8_t>(params.output_right_shift);
    conv.negative_shift_value =
        static_cast<uint8_t>(params.output_right_shift);
    conv.is_bias = 0;
    conv.is_per_chn = 0;
    conv.data_mem_type = 0;
    conv.ou_bits = 8;
    conv.weight_bits = 8;
    conv.dilation_h = 1;
    conv.dilation_w = 1;
    conv.batch_num = 1;
    conv.group = 1;
    AddLunaKernelProfileSample(&internal_profile->command_config,
                               LunaReadCycle() - phase_start);

    phase_start = LunaReadCycle();
    luna_cnn_static_para_t static_para;
    std::memset(&static_para, 0, sizeof(static_para));
    luna_split_conv_para_pack(
        &conv, &static_para,
        params.type == kPoolingInt8Max ? LUNA_MAX_POOLING
                                       : LUNA_MEAN_POOLING);
    AddLunaKernelProfileSample(&internal_profile->para_pack,
                               LunaReadCycle() - phase_start);

    phase_start = LunaReadCycle();
    int32_t status = 0;
    if (params.type == kPoolingInt8Max) {
      status = luna_max_pooling2d_i8o8(input_chw, output_chw, &static_para);
    } else {
      status = luna_mean_pooling2d_i8o8(input_chw, output_chw, &static_para);
    }
    AddLunaKernelProfileSample(&internal_profile->hardware_call,
                               LunaReadCycle() - phase_start);
    if (status != 0) {
      return kPoolingInt8LunaError;
    }

    phase_start = LunaReadCycle();
    TransposeOutputChwToNhwc(params, output_chw, output_data);
    AddLunaKernelProfileSample(&internal_profile->output_transform,
                               LunaReadCycle() - phase_start);

    phase_start = LunaReadCycle();
    ClampActivation(params, output_data, OutputSize(params));
    AddLunaKernelProfileSample(&internal_profile->activation,
                               LunaReadCycle() - phase_start);
    return kPoolingInt8Ok;
  }
#endif

  PoolingInt8Reference(params, input_data, output_data);
  return kPoolingInt8Fallback;
}

void ResetPoolingInt8InternalProfile() {
  ResetLunaKernelInternalProfile(&g_max_pool_internal_profile);
  ResetLunaKernelInternalProfile(&g_average_pool_internal_profile);
}

LunaKernelInternalProfile MaxPoolingInt8InternalProfile() {
  return g_max_pool_internal_profile;
}

LunaKernelInternalProfile AveragePoolingInt8InternalProfile() {
  return g_average_pool_internal_profile;
}

}  // namespace luna
}  // namespace tflite
