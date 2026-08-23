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
#include "tensorflow/lite/micro/kernels/luna/depthwise_conv2d_int8.h"

#include <algorithm>
#include <cstddef>
#include <cstring>

#include "tensorflow/lite/micro/kernels/luna/memory_config.h"
#include "tensorflow/lite/micro/kernels/luna/quantization_utils.h"

#if defined(LUNA_NPU)
extern "C" {
#include "luna/luna_basic_math.h"
#include "luna/luna_cnn_math.h"
#include "luna/luna_cnn_tools.h"
#include "luna/luna_matrix_math.h"
}
#ifdef bool
#undef bool
#endif
#endif

namespace tflite {
namespace luna {
namespace {

LunaKernelInternalProfile g_internal_profile;

#if defined(LUNA_NPU)
constexpr int kMaxCachedFilterSums = 1024;

struct DepthwisePreparedFilterCache {
  bool valid;
  bool filter_sums_valid;
  const void* key;
  int8_t* packed_filter;
  int packed_filter_size;
  DepthwiseConv2DInt8Params params;
  luna_cnn_static_para_t static_para;
  int32_t filter_sums[kMaxCachedFilterSums];
};

DepthwisePreparedFilterCache g_prepared_filter_cache;
#endif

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

bool IsValidShape(const DepthwiseConv2DInt8Params& params) {
  if (params.batches <= 0 || params.input_height <= 0 ||
      params.input_width <= 0 || params.input_depth <= 0 ||
      params.filter_height <= 0 || params.filter_width <= 0 ||
      params.depth_multiplier <= 0 || params.output_height <= 0 ||
      params.output_width <= 0 || params.output_depth <= 0 ||
      params.stride_height <= 0 || params.stride_width <= 0 ||
      params.dilation_height <= 0 || params.dilation_width <= 0 ||
      params.pad_height < 0 || params.pad_width < 0 ||
      params.output_depth != params.input_depth * params.depth_multiplier) {
    return false;
  }

  const int effective_filter_height =
      (params.filter_height - 1) * params.dilation_height + 1;
  const int effective_filter_width =
      (params.filter_width - 1) * params.dilation_width + 1;
  const int expected_output_height =
      (params.input_height + 2 * params.pad_height - effective_filter_height) /
          params.stride_height +
      1;
  const int expected_output_width =
      (params.input_width + 2 * params.pad_width - effective_filter_width) /
          params.stride_width +
      1;
  return expected_output_height == params.output_height &&
         expected_output_width == params.output_width;
}

int InputSize(const DepthwiseConv2DInt8Params& params) {
  return params.batches * params.input_height * params.input_width *
         params.input_depth;
}

int OutputSize(const DepthwiseConv2DInt8Params& params) {
  return params.batches * params.output_height * params.output_width *
         params.output_depth;
}

int RawFilterSize(const DepthwiseConv2DInt8Params& params) {
  return params.output_depth * params.filter_height * params.filter_width;
}

int PackedFilterSize(const DepthwiseConv2DInt8Params& params) {
  return AlignUp(params.input_depth, 8) * params.filter_width *
         AlignUp(params.filter_height, 2);
}

#if defined(LUNA_NPU)
bool SamePreparedFilterParams(const DepthwiseConv2DInt8Params& lhs,
                              const DepthwiseConv2DInt8Params& rhs) {
  return lhs.input_zero_point == rhs.input_zero_point &&
         lhs.filter_zero_point == rhs.filter_zero_point &&
         lhs.output_zero_point == rhs.output_zero_point &&
         lhs.output_right_shift == rhs.output_right_shift &&
         lhs.activation_min == rhs.activation_min &&
         lhs.activation_max == rhs.activation_max &&
         lhs.batches == rhs.batches && lhs.input_height == rhs.input_height &&
         lhs.input_width == rhs.input_width &&
         lhs.input_depth == rhs.input_depth &&
         lhs.filter_height == rhs.filter_height &&
         lhs.filter_width == rhs.filter_width &&
         lhs.depth_multiplier == rhs.depth_multiplier &&
         lhs.output_height == rhs.output_height &&
         lhs.output_width == rhs.output_width &&
         lhs.output_depth == rhs.output_depth &&
         lhs.stride_height == rhs.stride_height &&
         lhs.stride_width == rhs.stride_width &&
         lhs.dilation_height == rhs.dilation_height &&
         lhs.dilation_width == rhs.dilation_width &&
         lhs.pad_height == rhs.pad_height && lhs.pad_width == rhs.pad_width;
}

bool CanCacheFilterSums(const DepthwiseConv2DInt8Params& params) {
  return params.output_depth <= kMaxCachedFilterSums;
}

void ComputeFilterChannelSums(const DepthwiseConv2DInt8Params& params,
                              const int8_t* filter_data, int32_t* filter_sums) {
  for (int channel = 0; channel < params.output_depth; ++channel) {
    int32_t filter_channel_sum = 0;
    for (int filter_y = 0; filter_y < params.filter_height; ++filter_y) {
      for (int filter_x = 0; filter_x < params.filter_width; ++filter_x) {
        const int filter_offset = ((filter_y * params.filter_width + filter_x) *
                                   params.output_depth) +
                                  channel;
        filter_channel_sum += filter_data[filter_offset];
      }
    }
    filter_sums[channel] = filter_channel_sum;
  }
}

bool PreparedFilterCacheHit(const DepthwiseConv2DInt8Params& params,
                            const void* key, int8_t* packed_filter,
                            int packed_filter_size) {
  return key != nullptr && g_prepared_filter_cache.valid &&
         g_prepared_filter_cache.key == key &&
         g_prepared_filter_cache.packed_filter == packed_filter &&
         g_prepared_filter_cache.packed_filter_size == packed_filter_size &&
         SamePreparedFilterParams(g_prepared_filter_cache.params, params);
}

void StorePreparedFilterCache(const DepthwiseConv2DInt8Params& params,
                              const void* key, int8_t* packed_filter,
                              int packed_filter_size,
                              const luna_cnn_static_para_t& static_para) {
  if (key == nullptr) {
    g_prepared_filter_cache.valid = false;
    return;
  }

  g_prepared_filter_cache.valid = true;
  g_prepared_filter_cache.filter_sums_valid = false;
  g_prepared_filter_cache.key = key;
  g_prepared_filter_cache.packed_filter = packed_filter;
  g_prepared_filter_cache.packed_filter_size = packed_filter_size;
  g_prepared_filter_cache.params = params;
  g_prepared_filter_cache.static_para = static_para;
}

const int32_t* PreparedFilterSums(const DepthwiseConv2DInt8Params& params,
                                  const void* key, int8_t* packed_filter,
                                  int packed_filter_size,
                                  const int8_t* filter_data) {
  if (params.input_zero_point == 0 ||
      !PreparedFilterCacheHit(params, key, packed_filter, packed_filter_size) ||
      !CanCacheFilterSums(params)) {
    return nullptr;
  }

  if (!g_prepared_filter_cache.filter_sums_valid) {
    ComputeFilterChannelSums(params, filter_data,
                             g_prepared_filter_cache.filter_sums);
    g_prepared_filter_cache.filter_sums_valid = true;
  }
  return g_prepared_filter_cache.filter_sums;
}
#endif

bool IsSupportedLunaRequantizedShape(const DepthwiseConv2DInt8Params& params) {
  const bool supported_stride =
      (params.stride_height == 1 && params.stride_width == 1) ||
      (params.stride_height == 2 && params.stride_width == 2);
  return params.batches == 1 && params.depth_multiplier == 1 &&
         params.filter_height == 3 && params.filter_width == 3 &&
         supported_stride && params.dilation_height == 1 &&
         params.dilation_width == 1 && params.pad_height == 0 &&
         params.pad_width == 0;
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

void ClampActivation(const DepthwiseConv2DInt8Params& params, int8_t* data,
                     int size) {
  for (int i = 0; i < size; ++i) {
    int32_t value = data[i];
    value = std::max(value, params.activation_min);
    value = std::min(value, params.activation_max);
    data[i] = static_cast<int8_t>(value);
  }
}

void RequantizeOutputChwToNhwc(const DepthwiseConv2DInt8Params& params,
                               int32_t* output_accumulator_chw,
                               const int8_t* filter_data,
                               const int32_t* output_multiplier,
                               const int* output_shift,
                               const int32_t* filter_sums, int8_t* output_data,
                               int output_depth_stride) {
  const int output_plane_size = params.output_height * params.output_width;
#if defined(LUNA_NPU)
  const bool output_accumulators_prescaled = params.input_zero_point == 0;
  if (params.input_zero_point == 0) {
    for (int channel = 0; channel < params.output_depth; ++channel) {
      if (output_shift[channel] <= 0) {
        int32_t* accumulator =
            output_accumulator_chw + channel * output_plane_size;
        if (luna_scale_i32i32o32(accumulator, output_multiplier[channel],
                                 accumulator, output_plane_size, 31) != 0) {
          for (int i = 0; i < output_plane_size; ++i) {
            accumulator[i] = SaturatingRoundingDoublingHighMul(
                accumulator[i], output_multiplier[channel]);
          }
        }
      }
    }
  }
#else
  constexpr bool output_accumulators_prescaled = false;
#endif
  for (int channel = 0; channel < params.output_depth; ++channel) {
    int32_t filter_channel_sum = 0;
    if (params.input_zero_point != 0 && filter_sums != nullptr) {
      filter_channel_sum = filter_sums[channel];
    } else if (params.input_zero_point != 0) {
      for (int filter_y = 0; filter_y < params.filter_height; ++filter_y) {
        for (int filter_x = 0; filter_x < params.filter_width; ++filter_x) {
          const int filter_offset =
              ((filter_y * params.filter_width + filter_x) *
               params.output_depth) +
              channel;
          filter_channel_sum += filter_data[filter_offset];
        }
      }
    }

    const int32_t input_zero_point_correction =
        params.input_zero_point * filter_channel_sum;
    const int32_t channel_multiplier = output_multiplier[channel];
    const int channel_shift = output_shift[channel];
    const int32_t* accumulator =
        output_accumulator_chw + channel * output_plane_size;
    int8_t* output = output_data + channel;
    for (int i = 0; i < output_plane_size; ++i) {
      int32_t value = accumulator[i] - input_zero_point_correction;
      if (output_accumulators_prescaled && channel_shift <= 0) {
        value = RoundingDivideByPOT(value, -channel_shift);
      } else {
        value = MultiplyByQuantizedMultiplier(value, channel_multiplier,
                                              channel_shift);
      }
      value += params.output_zero_point;
      value = std::max(value, params.activation_min);
      value = std::min(value, params.activation_max);
      *output = ClampToInt8(value);
      output += output_depth_stride;
    }
  }
}

void TransposeInputNhwcToChw(const DepthwiseConv2DInt8Params& params,
                             const int8_t* input_data, int8_t* input_chw) {
  const int input_plane_size = params.input_height * params.input_width;
  switch (params.input_depth) {
    case 1:
      std::memcpy(input_chw, input_data, input_plane_size);
      return;
    case 2:
      for (int i = 0; i < input_plane_size; ++i) {
        const int8_t* input_pixel = input_data + i * 2;
        input_chw[i] = input_pixel[0];
        input_chw[input_plane_size + i] = input_pixel[1];
      }
      return;
    case 3:
      for (int i = 0; i < input_plane_size; ++i) {
        const int8_t* input_pixel = input_data + i * 3;
        input_chw[i] = input_pixel[0];
        input_chw[input_plane_size + i] = input_pixel[1];
        input_chw[2 * input_plane_size + i] = input_pixel[2];
      }
      return;
    case 4:
      for (int i = 0; i < input_plane_size; ++i) {
        const int8_t* input_pixel = input_data + i * 4;
        input_chw[i] = input_pixel[0];
        input_chw[input_plane_size + i] = input_pixel[1];
        input_chw[2 * input_plane_size + i] = input_pixel[2];
        input_chw[3 * input_plane_size + i] = input_pixel[3];
      }
      return;
    case 8:
      for (int i = 0; i < input_plane_size; ++i) {
        const int8_t* input_pixel = input_data + i * 8;
        input_chw[i] = input_pixel[0];
        input_chw[input_plane_size + i] = input_pixel[1];
        input_chw[2 * input_plane_size + i] = input_pixel[2];
        input_chw[3 * input_plane_size + i] = input_pixel[3];
        input_chw[4 * input_plane_size + i] = input_pixel[4];
        input_chw[5 * input_plane_size + i] = input_pixel[5];
        input_chw[6 * input_plane_size + i] = input_pixel[6];
        input_chw[7 * input_plane_size + i] = input_pixel[7];
      }
      return;
    default:
      break;
  }

#if defined(LUNA_NPU)
  if (luna_split_mat_trans_i8o8(input_data, input_chw, input_plane_size,
                                params.input_depth) == 0) {
    return;
  }
#endif

  constexpr int kSpatialBlockSize = 64;
  if ((params.input_depth & 3) == 0 &&
      (reinterpret_cast<uintptr_t>(input_data) & 3) == 0) {
    for (int block_start = 0; block_start < input_plane_size;
         block_start += kSpatialBlockSize) {
      const int block_size =
          std::min(kSpatialBlockSize, input_plane_size - block_start);
      for (int channel = 0; channel < params.input_depth; channel += 4) {
        const int8_t* source =
            input_data + block_start * params.input_depth + channel;
        int8_t* target0 =
            input_chw + channel * input_plane_size + block_start;
        int8_t* target1 = target0 + input_plane_size;
        int8_t* target2 = target1 + input_plane_size;
        int8_t* target3 = target2 + input_plane_size;
        for (int i = 0; i < block_size; ++i) {
          uint32_t packed;
          std::memcpy(&packed, source, sizeof(packed));
          target0[i] = static_cast<int8_t>(packed);
          target1[i] = static_cast<int8_t>(packed >> 8);
          target2[i] = static_cast<int8_t>(packed >> 16);
          target3[i] = static_cast<int8_t>(packed >> 24);
          source += params.input_depth;
        }
      }
    }
    return;
  }

  for (int block_start = 0; block_start < input_plane_size;
       block_start += kSpatialBlockSize) {
    const int block_size =
        std::min(kSpatialBlockSize, input_plane_size - block_start);
    for (int channel = 0; channel < params.input_depth; ++channel) {
      const int8_t* source =
          input_data + block_start * params.input_depth + channel;
      int8_t* target = input_chw + channel * input_plane_size + block_start;
      for (int i = 0; i < block_size; ++i) {
        target[i] = *source;
        source += params.input_depth;
      }
    }
  }
}

void TransposeOutputChwToNhwc(const DepthwiseConv2DInt8Params& params,
                              const int8_t* output_chw, int8_t* output_data) {
  for (int channel = 0; channel < params.output_depth; ++channel) {
    for (int height = 0; height < params.output_height; ++height) {
      for (int width = 0; width < params.output_width; ++width) {
        const int chw_offset =
            (channel * params.output_height + height) * params.output_width +
            width;
        const int nhwc_offset =
            ((height * params.output_width + width) * params.output_depth) +
            channel;
        output_data[nhwc_offset] = output_chw[chw_offset];
      }
    }
  }
}

void ConvertFilterHwcmToChw(const DepthwiseConv2DInt8Params& params,
                            const int8_t* filter_data, int8_t* filter_chw) {
  for (int input_channel = 0; input_channel < params.input_depth;
       ++input_channel) {
    for (int height = 0; height < params.filter_height; ++height) {
      for (int width = 0; width < params.filter_width; ++width) {
        const int output_channel = input_channel * params.depth_multiplier;
        const int hwc_offset =
            ((height * params.filter_width + width) * params.output_depth) +
            output_channel;
        const int chw_offset = (input_channel * params.filter_height + height) *
                                   params.filter_width +
                               width;
        filter_chw[chw_offset] = filter_data[hwc_offset];
      }
    }
  }
}

}  // namespace

bool IsDepthwiseConv2DInt8SupportedByLuna(
    const DepthwiseConv2DInt8Params& params) {
  if (!IsValidShape(params)) {
    return false;
  }

  if (params.activation_min < -128 || params.activation_max > 127 ||
      params.activation_min > params.activation_max) {
    return false;
  }

  return params.batches == 1 && params.depth_multiplier == 1 &&
         params.filter_height == 3 && params.filter_width == 3 &&
         params.stride_height == 1 && params.stride_width == 1 &&
         params.dilation_height == 1 && params.dilation_width == 1 &&
         params.pad_height == 1 && params.pad_width == 1 &&
         params.input_zero_point == 0 && params.filter_zero_point == 0 &&
         params.output_zero_point == 0 && params.output_right_shift == 0;
}

bool IsDepthwiseConv2DInt8RequantizedSupportedByLuna(
    const DepthwiseConv2DInt8Params& params) {
  if (!IsValidShape(params)) {
    return false;
  }

  if (params.activation_min < -128 || params.activation_max > 127 ||
      params.activation_min > params.activation_max) {
    return false;
  }

  return IsSupportedLunaRequantizedShape(params) &&
         params.filter_zero_point == 0;
}

int DepthwiseConv2DInt8ScratchBytes(const DepthwiseConv2DInt8Params& params) {
  if (!IsValidShape(params)) {
    return 0;
  }

  int offset = 0;
  offset = AlignUp(offset, 16) + InputSize(params);
  offset = AlignUp(offset, 16) + OutputSize(params);
  offset = AlignUp(offset, 16) + RawFilterSize(params);
  offset = AlignUp(offset, 16) + PackedFilterSize(params);
  return AlignUp(offset, 16);
}

int DepthwiseConv2DInt8RequantizedScratchBytes(
    const DepthwiseConv2DInt8Params& params) {
  if (!IsValidShape(params)) {
    return 0;
  }

  int offset = 0;
  offset = AlignUp(offset, 16) + InputSize(params);
  offset = AlignUp(offset, 16) +
           OutputSize(params) * static_cast<int>(sizeof(int32_t));
  offset = AlignUp(offset, 16) + RawFilterSize(params);
  offset = AlignUp(offset, 16) + PackedFilterSize(params);
  return AlignUp(offset, 16);
}

void DepthwiseConv2DInt8Reference(const DepthwiseConv2DInt8Params& params,
                                  const int8_t* input_data,
                                  const int8_t* filter_data,
                                  const int32_t* bias_data,
                                  int8_t* output_data) {
  for (int batch = 0; batch < params.batches; ++batch) {
    for (int out_y = 0; out_y < params.output_height; ++out_y) {
      for (int out_x = 0; out_x < params.output_width; ++out_x) {
        for (int in_c = 0; in_c < params.input_depth; ++in_c) {
          for (int multiplier = 0; multiplier < params.depth_multiplier;
               ++multiplier) {
            const int out_c = in_c * params.depth_multiplier + multiplier;
            int32_t acc = bias_data == nullptr ? 0 : bias_data[out_c];
            for (int filter_y = 0; filter_y < params.filter_height;
                 ++filter_y) {
              const int in_y = out_y * params.stride_height +
                               filter_y * params.dilation_height -
                               params.pad_height;
              if (in_y < 0 || in_y >= params.input_height) {
                continue;
              }
              for (int filter_x = 0; filter_x < params.filter_width;
                   ++filter_x) {
                const int in_x = out_x * params.stride_width +
                                 filter_x * params.dilation_width -
                                 params.pad_width;
                if (in_x < 0 || in_x >= params.input_width) {
                  continue;
                }
                const int input_offset =
                    ((batch * params.input_height + in_y) * params.input_width +
                     in_x) *
                        params.input_depth +
                    in_c;
                const int filter_offset =
                    ((filter_y * params.filter_width + filter_x) *
                     params.output_depth) +
                    out_c;
                const int32_t input_value =
                    input_data[input_offset] - params.input_zero_point;
                const int32_t filter_value =
                    filter_data[filter_offset] - params.filter_zero_point;
                acc += input_value * filter_value;
              }
            }

            acc = ApplyRightShift(acc, params.output_right_shift);
            acc += params.output_zero_point;
            acc = std::max(acc, params.activation_min);
            acc = std::min(acc, params.activation_max);
            const int output_offset =
                ((batch * params.output_height + out_y) * params.output_width +
                 out_x) *
                    params.output_depth +
                out_c;
            output_data[output_offset] = ClampToInt8(acc);
          }
        }
      }
    }
  }
}

DepthwiseConv2DInt8Status DepthwiseConv2DInt8(
    const DepthwiseConv2DInt8Params& params, const int8_t* input_data,
    const int8_t* filter_data, const int32_t* bias_data, int8_t* output_data,
    int8_t* scratch_data, int scratch_size) {
  if (input_data == nullptr || filter_data == nullptr ||
      output_data == nullptr || !IsValidShape(params)) {
    return kDepthwiseConv2DInt8InvalidArgument;
  }

  const int required_scratch_bytes = DepthwiseConv2DInt8ScratchBytes(params);
  const int bias_bytes =
      params.output_depth * static_cast<int>(sizeof(int32_t));
  const bool luna_buffers_accessible =
      scratch_data != nullptr && scratch_size >= required_scratch_bytes &&
      IsInLunaSharedMemory(scratch_data, required_scratch_bytes) &&
      bias_data != nullptr && IsInLunaSharedMemory(bias_data, bias_bytes);
  const bool can_use_luna =
      IsDepthwiseConv2DInt8SupportedByLuna(params) && luna_buffers_accessible;

#if defined(LUNA_NPU)
  if (can_use_luna) {
    int offset = 0;
    int8_t* input_chw = AlignPtr(scratch_data, offset, 16);
    offset = static_cast<int>(input_chw - scratch_data) + InputSize(params);
    int8_t* output_chw = AlignPtr(scratch_data, offset, 16);
    offset = static_cast<int>(output_chw - scratch_data) + OutputSize(params);
    int8_t* filter_chw = AlignPtr(scratch_data, offset, 16);
    offset =
        static_cast<int>(filter_chw - scratch_data) + RawFilterSize(params);
    int8_t* packed_filter = AlignPtr(scratch_data, offset, 16);

    uint64_t phase_start = LunaReadCycle();
    TransposeInputNhwcToChw(params, input_data, input_chw);
    AddLunaKernelProfileSample(&g_internal_profile.input_transform,
                               LunaReadCycle() - phase_start);

    phase_start = LunaReadCycle();
    ConvertFilterHwcmToChw(params, filter_data, filter_chw);
    AddLunaKernelProfileSample(&g_internal_profile.filter_transform,
                               LunaReadCycle() - phase_start);

    phase_start = LunaReadCycle();
    std::memset(output_chw, 0, OutputSize(params));
    std::memset(packed_filter, 0, PackedFilterSize(params));
    AddLunaKernelProfileSample(&g_internal_profile.scratch_clear,
                               LunaReadCycle() - phase_start);

    phase_start = LunaReadCycle();
    conv_struct_t conv;
    std::memset(&conv, 0, sizeof(conv));
    conv.input_c = static_cast<uint32_t>(params.input_depth);
    conv.input_h = static_cast<uint32_t>(params.input_height);
    conv.input_w = static_cast<uint32_t>(params.input_width);
    conv.output_c = static_cast<uint32_t>(params.output_depth);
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
    conv.positive_shift_value = 0;
    conv.negative_shift_value = 0;
    conv.is_bias = 1;
    conv.is_per_chn = 0;
    conv.data_mem_type = 0;
    conv.ou_bits = 8;
    conv.weight_bits = 8;
    conv.dilation_h = static_cast<uint8_t>(params.dilation_height);
    conv.dilation_w = static_cast<uint8_t>(params.dilation_width);
    conv.batch_num = 1;
    conv.group = 1;
    AddLunaKernelProfileSample(&g_internal_profile.command_config,
                               LunaReadCycle() - phase_start);

    phase_start = LunaReadCycle();
    reshape_weight_for_depthwise(filter_chw, packed_filter, &conv);
    AddLunaKernelProfileSample(&g_internal_profile.weight_pack,
                               LunaReadCycle() - phase_start);

    phase_start = LunaReadCycle();
    luna_cnn_static_para_t static_para;
    std::memset(&static_para, 0, sizeof(static_para));
    luna_split_conv_para_pack(&conv, &static_para, LUNA_DEPTHWISE);
    AddLunaKernelProfileSample(&g_internal_profile.para_pack,
                               LunaReadCycle() - phase_start);

    phase_start = LunaReadCycle();
    const int32_t status = luna_depthwise2d_i8i8o8(
        input_chw, packed_filter, const_cast<int32_t*>(bias_data), output_chw,
        &static_para);
    AddLunaKernelProfileSample(&g_internal_profile.hardware_call,
                               LunaReadCycle() - phase_start);
    if (status != 0) {
      return kDepthwiseConv2DInt8LunaError;
    }

    phase_start = LunaReadCycle();
    TransposeOutputChwToNhwc(params, output_chw, output_data);
    AddLunaKernelProfileSample(&g_internal_profile.output_transform,
                               LunaReadCycle() - phase_start);

    phase_start = LunaReadCycle();
    ClampActivation(params, output_data, OutputSize(params));
    AddLunaKernelProfileSample(&g_internal_profile.activation,
                               LunaReadCycle() - phase_start);
    return kDepthwiseConv2DInt8Ok;
  }
#endif

  DepthwiseConv2DInt8Reference(params, input_data, filter_data, bias_data,
                               output_data);
  return kDepthwiseConv2DInt8Fallback;
}

static DepthwiseConv2DInt8Status DepthwiseConv2DInt8RequantizedCachedFilterImpl(
    const DepthwiseConv2DInt8Params& params, const int8_t* input_data,
    const int8_t* filter_data, const int32_t* bias_data,
    const int32_t* output_multiplier, const int* output_shift,
    int8_t* output_data, int output_depth_stride, int8_t* scratch_data,
    int scratch_size, const void* filter_cache_key, bool input_is_chw) {
  if (input_data == nullptr || filter_data == nullptr ||
      output_multiplier == nullptr || output_shift == nullptr ||
      output_data == nullptr || output_depth_stride < params.output_depth ||
      !IsValidShape(params)) {
    return kDepthwiseConv2DInt8InvalidArgument;
  }

  const int required_scratch_bytes =
      DepthwiseConv2DInt8RequantizedScratchBytes(params);
  const int bias_bytes =
      params.output_depth * static_cast<int>(sizeof(int32_t));
  const bool luna_buffers_accessible =
      scratch_data != nullptr && scratch_size >= required_scratch_bytes &&
      IsInLunaSharedMemory(scratch_data, required_scratch_bytes) &&
      (!input_is_chw || IsInLunaSharedMemory(input_data, InputSize(params))) &&
      (bias_data == nullptr || IsInLunaSharedMemory(bias_data, bias_bytes));
  const bool can_use_luna =
      IsDepthwiseConv2DInt8RequantizedSupportedByLuna(params) &&
      luna_buffers_accessible;

#if defined(LUNA_NPU)
  if (can_use_luna) {
    int offset = 0;
    const int8_t* input_chw = input_data;
    if (!input_is_chw) {
      int8_t* input_chw_buffer = AlignPtr(scratch_data, offset, 16);
      offset =
          static_cast<int>(input_chw_buffer - scratch_data) + InputSize(params);
      input_chw = input_chw_buffer;
    }
    int32_t* output_accumulator_chw =
        reinterpret_cast<int32_t*>(AlignPtr(scratch_data, offset, 16));
    offset =
        static_cast<int>(reinterpret_cast<int8_t*>(output_accumulator_chw) -
                         scratch_data) +
        OutputSize(params) * static_cast<int>(sizeof(int32_t));
    int8_t* filter_chw = AlignPtr(scratch_data, offset, 16);
    offset =
        static_cast<int>(filter_chw - scratch_data) + RawFilterSize(params);
    int8_t* packed_filter = AlignPtr(scratch_data, offset, 16);

    const int packed_filter_size = PackedFilterSize(params);
    const bool prepared_filter_hit = PreparedFilterCacheHit(
        params, filter_cache_key, packed_filter, packed_filter_size);

    uint64_t phase_start = LunaReadCycle();
    if (!input_is_chw) {
      TransposeInputNhwcToChw(params, input_data,
                              const_cast<int8_t*>(input_chw));
      AddLunaKernelProfileSample(&g_internal_profile.input_transform,
                                 LunaReadCycle() - phase_start);
    }

    if (!prepared_filter_hit) {
      phase_start = LunaReadCycle();
      ConvertFilterHwcmToChw(params, filter_data, filter_chw);
      AddLunaKernelProfileSample(&g_internal_profile.filter_transform,
                                 LunaReadCycle() - phase_start);
    }

    phase_start = LunaReadCycle();
    std::memset(output_accumulator_chw, 0,
                OutputSize(params) * sizeof(int32_t));
    if (!prepared_filter_hit) {
      std::memset(packed_filter, 0, packed_filter_size);
    }
    AddLunaKernelProfileSample(&g_internal_profile.scratch_clear,
                               LunaReadCycle() - phase_start);

    luna_cnn_static_para_t static_para;
    if (prepared_filter_hit) {
      static_para = g_prepared_filter_cache.static_para;
    } else {
      phase_start = LunaReadCycle();
      conv_struct_t conv;
      std::memset(&conv, 0, sizeof(conv));
      conv.input_c = static_cast<uint32_t>(params.input_depth);
      conv.input_h = static_cast<uint32_t>(params.input_height);
      conv.input_w = static_cast<uint32_t>(params.input_width);
      conv.output_c = static_cast<uint32_t>(params.output_depth);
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
      conv.positive_shift_value = 0;
      conv.negative_shift_value = 0;
      conv.is_bias = bias_data == nullptr ? 0 : 1;
      conv.is_per_chn = 0;
      conv.data_mem_type = 0;
      conv.ou_bits = 32;
      conv.weight_bits = 8;
      conv.dilation_h = static_cast<uint8_t>(params.dilation_height);
      conv.dilation_w = static_cast<uint8_t>(params.dilation_width);
      conv.batch_num = 1;
      conv.group = 1;
      AddLunaKernelProfileSample(&g_internal_profile.command_config,
                                 LunaReadCycle() - phase_start);

      phase_start = LunaReadCycle();
      reshape_weight_for_depthwise(filter_chw, packed_filter, &conv);
      AddLunaKernelProfileSample(&g_internal_profile.weight_pack,
                                 LunaReadCycle() - phase_start);

      phase_start = LunaReadCycle();
      std::memset(&static_para, 0, sizeof(static_para));
      luna_split_conv_para_pack(&conv, &static_para, LUNA_DEPTHWISE);
      AddLunaKernelProfileSample(&g_internal_profile.para_pack,
                                 LunaReadCycle() - phase_start);
      StorePreparedFilterCache(params, filter_cache_key, packed_filter,
                               packed_filter_size, static_para);
    }

    phase_start = LunaReadCycle();
    const int32_t status = luna_depthwise2d_i8i8o32(
        const_cast<int8_t*>(input_chw), packed_filter,
        const_cast<int32_t*>(bias_data), output_accumulator_chw, &static_para);
    AddLunaKernelProfileSample(&g_internal_profile.hardware_call,
                               LunaReadCycle() - phase_start);
    if (status != 0) {
      return kDepthwiseConv2DInt8LunaError;
    }

    phase_start = LunaReadCycle();
    const int32_t* filter_sums =
        PreparedFilterSums(params, filter_cache_key, packed_filter,
                           packed_filter_size, filter_data);
    RequantizeOutputChwToNhwc(params, output_accumulator_chw, filter_data,
                              output_multiplier, output_shift, filter_sums,
                              output_data, output_depth_stride);
    AddLunaKernelProfileSample(&g_internal_profile.output_transform,
                               LunaReadCycle() - phase_start);
    return kDepthwiseConv2DInt8Ok;
  }
#endif

  return kDepthwiseConv2DInt8Fallback;
}

DepthwiseConv2DInt8Status DepthwiseConv2DInt8RequantizedCachedFilter(
    const DepthwiseConv2DInt8Params& params, const int8_t* input_data,
    const int8_t* filter_data, const int32_t* bias_data,
    const int32_t* output_multiplier, const int* output_shift,
    int8_t* output_data, int output_depth_stride, int8_t* scratch_data,
    int scratch_size, const void* filter_cache_key) {
  return DepthwiseConv2DInt8RequantizedCachedFilterImpl(
      params, input_data, filter_data, bias_data, output_multiplier,
      output_shift, output_data, output_depth_stride, scratch_data,
      scratch_size, filter_cache_key, false);
}

DepthwiseConv2DInt8Status DepthwiseConv2DInt8Requantized(
    const DepthwiseConv2DInt8Params& params, const int8_t* input_data,
    const int8_t* filter_data, const int32_t* bias_data,
    const int32_t* output_multiplier, const int* output_shift,
    int8_t* output_data, int8_t* scratch_data, int scratch_size) {
  return DepthwiseConv2DInt8RequantizedCachedFilter(
      params, input_data, filter_data, bias_data, output_multiplier,
      output_shift, output_data, params.output_depth, scratch_data,
      scratch_size, nullptr);
}

void ResetDepthwiseConv2DInt8InternalProfile() {
  ResetLunaKernelInternalProfile(&g_internal_profile);
#if defined(LUNA_NPU)
  g_prepared_filter_cache.valid = false;
  g_prepared_filter_cache.filter_sums_valid = false;
#endif
}

LunaKernelInternalProfile DepthwiseConv2DInt8InternalProfile() {
  return g_internal_profile;
}

}  // namespace luna
}  // namespace tflite
