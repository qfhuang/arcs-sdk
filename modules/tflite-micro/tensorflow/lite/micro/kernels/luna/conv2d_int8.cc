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
#include "tensorflow/lite/micro/kernels/luna/conv2d_int8.h"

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

struct Conv2DPreparedFilterCache {
  bool valid;
  bool filter_sums_valid;
  const void* key;
  int8_t* packed_filter;
  int packed_filter_size;
  Conv2DInt8Params params;
  luna_cnn_static_para_t static_para;
  int32_t filter_sums[kMaxCachedFilterSums];
};

Conv2DPreparedFilterCache g_prepared_filter_cache;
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

bool IsValidShape(const Conv2DInt8Params& params) {
  if (params.batches <= 0 || params.input_height <= 0 ||
      params.input_width <= 0 || params.input_depth <= 0 ||
      params.filter_height <= 0 || params.filter_width <= 0 ||
      params.output_depth <= 0 || params.output_height <= 0 ||
      params.output_width <= 0 || params.stride_height <= 0 ||
      params.stride_width <= 0 || params.dilation_height <= 0 ||
      params.dilation_width <= 0 || params.pad_height < 0 ||
      params.pad_width < 0) {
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

int OutputSize(const Conv2DInt8Params& params) {
  return params.batches * params.output_height * params.output_width *
         params.output_depth;
}

int InputSize(const Conv2DInt8Params& params) {
  return params.batches * params.input_height * params.input_width *
         params.input_depth;
}

int RawFilterSize(const Conv2DInt8Params& params) {
  return params.output_depth * params.input_depth * params.filter_height *
         params.filter_width;
}

int PackedFilterSize(const Conv2DInt8Params& params) {
  return AlignUp(params.output_depth, 4) * AlignUp(params.input_depth, 8) *
         params.filter_height * params.filter_width;
}

#if defined(LUNA_NPU)
bool SamePreparedFilterParams(const Conv2DInt8Params& lhs,
                              const Conv2DInt8Params& rhs) {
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
         lhs.output_depth == rhs.output_depth &&
         lhs.output_height == rhs.output_height &&
         lhs.output_width == rhs.output_width &&
         lhs.stride_height == rhs.stride_height &&
         lhs.stride_width == rhs.stride_width &&
         lhs.dilation_height == rhs.dilation_height &&
         lhs.dilation_width == rhs.dilation_width &&
         lhs.pad_height == rhs.pad_height && lhs.pad_width == rhs.pad_width;
}

bool CanCacheFilterSums(const Conv2DInt8Params& params) {
  return params.output_depth <= kMaxCachedFilterSums;
}

void ComputeFilterChannelSums(const Conv2DInt8Params& params,
                              const int8_t* filter_data, int32_t* filter_sums) {
  for (int channel = 0; channel < params.output_depth; ++channel) {
    int32_t filter_channel_sum = 0;
    for (int filter_y = 0; filter_y < params.filter_height; ++filter_y) {
      for (int filter_x = 0; filter_x < params.filter_width; ++filter_x) {
        for (int input = 0; input < params.input_depth; ++input) {
          const int filter_offset =
              ((channel * params.filter_height + filter_y) *
                   params.filter_width +
               filter_x) *
                  params.input_depth +
              input;
          filter_channel_sum += filter_data[filter_offset];
        }
      }
    }
    filter_sums[channel] = filter_channel_sum;
  }
}

bool PreparedFilterCacheHit(const Conv2DInt8Params& params, const void* key,
                            int8_t* packed_filter, int packed_filter_size) {
  return key != nullptr && g_prepared_filter_cache.valid &&
         g_prepared_filter_cache.key == key &&
         g_prepared_filter_cache.packed_filter == packed_filter &&
         g_prepared_filter_cache.packed_filter_size == packed_filter_size &&
         SamePreparedFilterParams(g_prepared_filter_cache.params, params);
}

void StorePreparedFilterCache(const Conv2DInt8Params& params, const void* key,
                              int8_t* packed_filter, int packed_filter_size,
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

const int32_t* PreparedFilterSums(const Conv2DInt8Params& params,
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

bool SamePreparedFilterGeometry(const Conv2DInt8Params& lhs,
                                const Conv2DInt8Params& rhs) {
  return lhs.input_depth == rhs.input_depth &&
         lhs.filter_height == rhs.filter_height &&
         lhs.filter_width == rhs.filter_width &&
         lhs.output_depth == rhs.output_depth;
}

void PopulateConvStruct(const Conv2DInt8Params& params, bool has_bias,
                        conv_struct_t* conv) {
  std::memset(conv, 0, sizeof(*conv));
  conv->input_c = static_cast<uint32_t>(params.input_depth);
  conv->input_h = static_cast<uint32_t>(params.input_height);
  conv->input_w = static_cast<uint32_t>(params.input_width);
  conv->output_c = static_cast<uint32_t>(params.output_depth);
  conv->output_h = static_cast<uint32_t>(params.output_height);
  conv->output_w = static_cast<uint32_t>(params.output_width);
  conv->weight_h = static_cast<uint8_t>(params.filter_height);
  conv->weight_w = static_cast<uint8_t>(params.filter_width);
  conv->stride_h = static_cast<uint8_t>(params.stride_height);
  conv->stride_w = static_cast<uint8_t>(params.stride_width);
  conv->padding_h_up = static_cast<uint8_t>(params.pad_height);
  conv->padding_h_down = static_cast<uint8_t>(params.pad_height);
  conv->padding_w_left = static_cast<uint8_t>(params.pad_width);
  conv->padding_w_right = static_cast<uint8_t>(params.pad_width);
  conv->activation_type = NO_ACTIVE;
  conv->positive_shift_type = ShiftType_FloorX05;
  conv->negative_shift_type = ShiftType_FloorX05;
  conv->positive_shift_value = 0;
  conv->negative_shift_value = 0;
  conv->is_bias = has_bias ? 1 : 0;
  conv->is_per_chn = 0;
  conv->data_mem_type = 0;
  conv->ou_bits = 32;
  conv->weight_bits = 8;
  conv->dilation_h = static_cast<uint8_t>(params.dilation_height);
  conv->dilation_w = static_cast<uint8_t>(params.dilation_width);
  conv->batch_num = 1;
  conv->group = 1;
}
#endif

bool IsSupportedLunaShape(const Conv2DInt8Params& params) {
  const bool supported_kernel =
      (params.filter_height == 1 && params.filter_width == 1) ||
      (params.filter_height == 3 && params.filter_width == 3) ||
      (params.filter_height == 5 && params.filter_width == 5);
  const bool supported_stride =
      (params.stride_height == 1 && params.stride_width == 1) ||
      (params.filter_height == 3 && params.filter_width == 3 &&
       params.stride_height == 2 && params.stride_width == 2);
  return params.batches == 1 && params.dilation_height == 1 &&
         params.dilation_width == 1 && supported_kernel && supported_stride &&
         params.pad_height == 0 && params.pad_width == 0;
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

void ClampActivation(const Conv2DInt8Params& params, int8_t* data, int size) {
  for (int i = 0; i < size; ++i) {
    int32_t value = data[i];
    value = std::max(value, params.activation_min);
    value = std::min(value, params.activation_max);
    data[i] = static_cast<int8_t>(value);
  }
}

void RequantizeOutputChwToNhwc(const Conv2DInt8Params& params,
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
  if (params.input_zero_point == 0 || filter_sums != nullptr) {
    constexpr int kSpatialBlockSize = 16;
    for (int block_start = 0; block_start < output_plane_size;
         block_start += kSpatialBlockSize) {
      const int block_size =
          std::min(kSpatialBlockSize, output_plane_size - block_start);
      for (int channel = 0; channel < params.output_depth; ++channel) {
        const int32_t input_zero_point_correction =
            params.input_zero_point == 0
                ? 0
                : params.input_zero_point * filter_sums[channel];
        const int32_t channel_multiplier = output_multiplier[channel];
        const int channel_shift = output_shift[channel];
        const int32_t* accumulator = output_accumulator_chw +
                                     channel * output_plane_size + block_start;
        int8_t* output =
            output_data + block_start * output_depth_stride + channel;
        for (int i = 0; i < block_size; ++i) {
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
    return;
  }

  for (int channel = 0; channel < params.output_depth; ++channel) {
    int32_t filter_channel_sum = 0;
    if (params.input_zero_point != 0 && filter_sums != nullptr) {
      filter_channel_sum = filter_sums[channel];
    } else if (params.input_zero_point != 0) {
      for (int filter_y = 0; filter_y < params.filter_height; ++filter_y) {
        for (int filter_x = 0; filter_x < params.filter_width; ++filter_x) {
          for (int input = 0; input < params.input_depth; ++input) {
            const int filter_offset =
                ((channel * params.filter_height + filter_y) *
                     params.filter_width +
                 filter_x) *
                    params.input_depth +
                input;
            filter_channel_sum += filter_data[filter_offset];
          }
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

void TransposeInputNhwcToChw(const Conv2DInt8Params& params,
                             const int8_t* input_data, int8_t* input_chw) {
  for (int channel = 0; channel < params.input_depth; ++channel) {
    for (int height = 0; height < params.input_height; ++height) {
      for (int width = 0; width < params.input_width; ++width) {
        const int nhwc_offset =
            ((height * params.input_width + width) * params.input_depth) +
            channel;
        const int chw_offset =
            (channel * params.input_height + height) * params.input_width +
            width;
        input_chw[chw_offset] = input_data[nhwc_offset];
      }
    }
  }
}

void TransposeOutputChwToNhwc(const Conv2DInt8Params& params,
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

void ConvertFilterOhwiToOihw(const Conv2DInt8Params& params,
                             const int8_t* filter_data, int8_t* filter_oihw) {
  for (int output = 0; output < params.output_depth; ++output) {
    for (int input = 0; input < params.input_depth; ++input) {
      for (int height = 0; height < params.filter_height; ++height) {
        for (int width = 0; width < params.filter_width; ++width) {
          const int ohwi_offset =
              ((output * params.filter_height + height) * params.filter_width +
               width) *
                  params.input_depth +
              input;
          const int oihw_offset =
              ((output * params.input_depth + input) * params.filter_height +
               height) *
                  params.filter_width +
              width;
          filter_oihw[oihw_offset] = filter_data[ohwi_offset];
        }
      }
    }
  }
}

}  // namespace

bool IsConv2DInt8SupportedByLuna(const Conv2DInt8Params& params) {
  if (!IsValidShape(params)) {
    return false;
  }

  if (params.activation_min < -128 || params.activation_max > 127 ||
      params.activation_min > params.activation_max) {
    return false;
  }

  return IsSupportedLunaShape(params) && params.input_zero_point == 0 &&
         params.filter_zero_point == 0 && params.output_zero_point == 0 &&
         params.output_right_shift == 0;
}

bool IsConv2DInt8RequantizedSupportedByLuna(const Conv2DInt8Params& params) {
  if (!IsValidShape(params)) {
    return false;
  }

  if (params.activation_min < -128 || params.activation_max > 127 ||
      params.activation_min > params.activation_max) {
    return false;
  }

  return IsSupportedLunaShape(params) && params.filter_zero_point == 0;
}

int Conv2DInt8ScratchBytes(const Conv2DInt8Params& params) {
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

int Conv2DInt8RequantizedScratchBytes(const Conv2DInt8Params& params) {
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

int Conv2DInt8PackedFilterBytes(const Conv2DInt8Params& params) {
  if (!IsValidShape(params)) {
    return 0;
  }

  return PackedFilterSize(params);
}

int Conv2DInt8FilterSumsBytes(const Conv2DInt8Params& params) {
  if (!IsValidShape(params) || params.input_zero_point == 0) {
    return 0;
  }

  return params.output_depth * static_cast<int>(sizeof(int32_t));
}

int Conv2DInt8RequantizedPreparedScratchBytes(const Conv2DInt8Params& params) {
  if (!IsValidShape(params)) {
    return 0;
  }

  int offset = 0;
  offset = AlignUp(offset, 16) + InputSize(params);
  offset = AlignUp(offset, 16) +
           OutputSize(params) * static_cast<int>(sizeof(int32_t));
  return AlignUp(offset, 16);
}

Conv2DInt8Status Conv2DInt8PrepareFilter(
    const Conv2DInt8Params& params, const int8_t* filter_data, bool has_bias,
    Conv2DInt8PreparedFilter* prepared_filter, int8_t* packed_filter_buffer,
    int packed_filter_buffer_size, int32_t* filter_sums_buffer,
    int filter_sums_count) {
  if (filter_data == nullptr || prepared_filter == nullptr ||
      packed_filter_buffer == nullptr || !IsValidShape(params)) {
    return kConv2DInt8InvalidArgument;
  }

  const int packed_filter_size = PackedFilterSize(params);
  const int filter_sums_required =
      params.input_zero_point == 0 ? 0 : params.output_depth;
  if (packed_filter_buffer_size < packed_filter_size ||
      filter_sums_count < filter_sums_required ||
      (filter_sums_required > 0 && filter_sums_buffer == nullptr)) {
    return kConv2DInt8InvalidArgument;
  }

  if (!IsConv2DInt8RequantizedSupportedByLuna(params)) {
    return kConv2DInt8Fallback;
  }

#if defined(LUNA_NPU)
  const int raw_filter_size = RawFilterSize(params);
  if (raw_filter_size > static_cast<int>(kLunaWorkspaceBytes)) {
    return kConv2DInt8InvalidArgument;
  }

  int8_t* filter_oihw = reinterpret_cast<int8_t*>(kLunaWorkspaceBase);
  ConvertFilterOhwiToOihw(params, filter_data, filter_oihw);
  std::memset(packed_filter_buffer, 0, packed_filter_size);

  conv_struct_t conv;
  PopulateConvStruct(params, has_bias, &conv);
  reshape_weight_for_conv(filter_oihw, packed_filter_buffer, &conv);

  if (filter_sums_required > 0) {
    ComputeFilterChannelSums(params, filter_data, filter_sums_buffer);
  }

  prepared_filter->valid = true;
  prepared_filter->params = params;
  prepared_filter->packed_filter = packed_filter_buffer;
  prepared_filter->filter_sums =
      filter_sums_required > 0 ? filter_sums_buffer : nullptr;
  prepared_filter->packed_filter_size = packed_filter_size;
  prepared_filter->filter_sums_count = filter_sums_required;
  return kConv2DInt8Ok;
#else
  (void)has_bias;
  (void)filter_sums_buffer;
  std::memset(prepared_filter, 0, sizeof(*prepared_filter));
  return kConv2DInt8Fallback;
#endif
}

void Conv2DInt8Reference(const Conv2DInt8Params& params,
                         const int8_t* input_data, const int8_t* filter_data,
                         const int32_t* bias_data, int8_t* output_data) {
  for (int batch = 0; batch < params.batches; ++batch) {
    for (int out_y = 0; out_y < params.output_height; ++out_y) {
      for (int out_x = 0; out_x < params.output_width; ++out_x) {
        for (int out_c = 0; out_c < params.output_depth; ++out_c) {
          int32_t acc = bias_data == nullptr ? 0 : bias_data[out_c];
          for (int filter_y = 0; filter_y < params.filter_height; ++filter_y) {
            const int in_y = out_y * params.stride_height +
                             filter_y * params.dilation_height -
                             params.pad_height;
            if (in_y < 0 || in_y >= params.input_height) {
              continue;
            }
            for (int filter_x = 0; filter_x < params.filter_width; ++filter_x) {
              const int in_x = out_x * params.stride_width +
                               filter_x * params.dilation_width -
                               params.pad_width;
              if (in_x < 0 || in_x >= params.input_width) {
                continue;
              }
              for (int in_c = 0; in_c < params.input_depth; ++in_c) {
                const int input_offset =
                    ((batch * params.input_height + in_y) * params.input_width +
                     in_x) *
                        params.input_depth +
                    in_c;
                const int filter_offset =
                    ((out_c * params.filter_height + filter_y) *
                         params.filter_width +
                     filter_x) *
                        params.input_depth +
                    in_c;
                const int32_t input_value =
                    input_data[input_offset] - params.input_zero_point;
                const int32_t filter_value =
                    filter_data[filter_offset] - params.filter_zero_point;
                acc += input_value * filter_value;
              }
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

Conv2DInt8Status Conv2DInt8(const Conv2DInt8Params& params,
                            const int8_t* input_data, const int8_t* filter_data,
                            const int32_t* bias_data, int8_t* output_data,
                            int8_t* scratch_data, int scratch_size) {
  if (input_data == nullptr || filter_data == nullptr ||
      output_data == nullptr || !IsValidShape(params)) {
    return kConv2DInt8InvalidArgument;
  }

  const int required_scratch_bytes = Conv2DInt8ScratchBytes(params);
  const int bias_bytes =
      params.output_depth * static_cast<int>(sizeof(int32_t));
  const bool luna_buffers_accessible =
      scratch_data != nullptr && scratch_size >= required_scratch_bytes &&
      IsInLunaSharedMemory(scratch_data, required_scratch_bytes) &&
      bias_data != nullptr && IsInLunaSharedMemory(bias_data, bias_bytes);
  const bool can_use_luna =
      IsConv2DInt8SupportedByLuna(params) && luna_buffers_accessible;

#if defined(LUNA_NPU)
  if (can_use_luna) {
    int offset = 0;
    int8_t* input_chw = AlignPtr(scratch_data, offset, 16);
    offset = static_cast<int>(input_chw - scratch_data) + InputSize(params);
    int8_t* output_chw = AlignPtr(scratch_data, offset, 16);
    offset = static_cast<int>(output_chw - scratch_data) + OutputSize(params);
    int8_t* filter_oihw = AlignPtr(scratch_data, offset, 16);
    offset =
        static_cast<int>(filter_oihw - scratch_data) + RawFilterSize(params);
    int8_t* packed_filter = AlignPtr(scratch_data, offset, 16);

    uint64_t phase_start = LunaReadCycle();
    TransposeInputNhwcToChw(params, input_data, input_chw);
    AddLunaKernelProfileSample(&g_internal_profile.input_transform,
                               LunaReadCycle() - phase_start);

    phase_start = LunaReadCycle();
    ConvertFilterOhwiToOihw(params, filter_data, filter_oihw);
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
    reshape_weight_for_conv(filter_oihw, packed_filter, &conv);
    AddLunaKernelProfileSample(&g_internal_profile.weight_pack,
                               LunaReadCycle() - phase_start);

    phase_start = LunaReadCycle();
    luna_cnn_static_para_t static_para;
    std::memset(&static_para, 0, sizeof(static_para));
    luna_split_conv_para_pack(&conv, &static_para, LUNA_CONV);
    AddLunaKernelProfileSample(&g_internal_profile.para_pack,
                               LunaReadCycle() - phase_start);

    phase_start = LunaReadCycle();
    const int32_t status = luna_conv2d_i8i8o8(input_chw, packed_filter,
                                              const_cast<int32_t*>(bias_data),
                                              output_chw, &static_para);
    AddLunaKernelProfileSample(&g_internal_profile.hardware_call,
                               LunaReadCycle() - phase_start);
    if (status != 0) {
      return kConv2DInt8LunaError;
    }

    phase_start = LunaReadCycle();
    TransposeOutputChwToNhwc(params, output_chw, output_data);
    AddLunaKernelProfileSample(&g_internal_profile.output_transform,
                               LunaReadCycle() - phase_start);

    phase_start = LunaReadCycle();
    ClampActivation(params, output_data, OutputSize(params));
    AddLunaKernelProfileSample(&g_internal_profile.activation,
                               LunaReadCycle() - phase_start);
    return kConv2DInt8Ok;
  }
#endif

  Conv2DInt8Reference(params, input_data, filter_data, bias_data, output_data);
  return kConv2DInt8Fallback;
}

static Conv2DInt8Status Conv2DInt8RequantizedCachedFilterImpl(
    const Conv2DInt8Params& params, const int8_t* input_data,
    const int8_t* filter_data, const int32_t* bias_data,
    const int32_t* output_multiplier, const int* output_shift,
    int8_t* output_data, int output_depth_stride, int8_t* scratch_data,
    int scratch_size, const void* filter_cache_key, bool input_is_chw) {
  if (input_data == nullptr || filter_data == nullptr ||
      output_multiplier == nullptr || output_shift == nullptr ||
      output_data == nullptr || output_depth_stride < params.output_depth ||
      !IsValidShape(params)) {
    return kConv2DInt8InvalidArgument;
  }

  const int required_scratch_bytes = Conv2DInt8RequantizedScratchBytes(params);
  const int bias_bytes =
      params.output_depth * static_cast<int>(sizeof(int32_t));
  const bool luna_buffers_accessible =
      scratch_data != nullptr && scratch_size >= required_scratch_bytes &&
      IsInLunaSharedMemory(scratch_data, required_scratch_bytes) &&
      (!input_is_chw || IsInLunaSharedMemory(input_data, InputSize(params))) &&
      (bias_data == nullptr || IsInLunaSharedMemory(bias_data, bias_bytes));
  const bool can_use_luna =
      IsConv2DInt8RequantizedSupportedByLuna(params) && luna_buffers_accessible;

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
    int8_t* filter_oihw = AlignPtr(scratch_data, offset, 16);
    offset =
        static_cast<int>(filter_oihw - scratch_data) + RawFilterSize(params);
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
      ConvertFilterOhwiToOihw(params, filter_data, filter_oihw);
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
      PopulateConvStruct(params, bias_data != nullptr, &conv);
      AddLunaKernelProfileSample(&g_internal_profile.command_config,
                                 LunaReadCycle() - phase_start);

      phase_start = LunaReadCycle();
      reshape_weight_for_conv(filter_oihw, packed_filter, &conv);
      AddLunaKernelProfileSample(&g_internal_profile.weight_pack,
                                 LunaReadCycle() - phase_start);

      phase_start = LunaReadCycle();
      std::memset(&static_para, 0, sizeof(static_para));
      luna_split_conv_para_pack(&conv, &static_para, LUNA_CONV);
      AddLunaKernelProfileSample(&g_internal_profile.para_pack,
                                 LunaReadCycle() - phase_start);
      StorePreparedFilterCache(params, filter_cache_key, packed_filter,
                               packed_filter_size, static_para);
    }

    phase_start = LunaReadCycle();
    const int32_t status = luna_conv2d_i8i8o32(
        const_cast<int8_t*>(input_chw), packed_filter,
        const_cast<int32_t*>(bias_data), output_accumulator_chw, &static_para);
    AddLunaKernelProfileSample(&g_internal_profile.hardware_call,
                               LunaReadCycle() - phase_start);
    if (status != 0) {
      return kConv2DInt8LunaError;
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
    return kConv2DInt8Ok;
  }
#endif

  return kConv2DInt8Fallback;
}

Conv2DInt8Status Conv2DInt8RequantizedCachedFilter(
    const Conv2DInt8Params& params, const int8_t* input_data,
    const int8_t* filter_data, const int32_t* bias_data,
    const int32_t* output_multiplier, const int* output_shift,
    int8_t* output_data, int output_depth_stride, int8_t* scratch_data,
    int scratch_size, const void* filter_cache_key) {
  return Conv2DInt8RequantizedCachedFilterImpl(
      params, input_data, filter_data, bias_data, output_multiplier,
      output_shift, output_data, output_depth_stride, scratch_data,
      scratch_size, filter_cache_key, false);
}

Conv2DInt8Status Conv2DInt8RequantizedCachedFilterChwInput(
    const Conv2DInt8Params& params, const int8_t* input_chw_data,
    const int8_t* filter_data, const int32_t* bias_data,
    const int32_t* output_multiplier, const int* output_shift,
    int8_t* output_data, int output_depth_stride, int8_t* scratch_data,
    int scratch_size, const void* filter_cache_key) {
  return Conv2DInt8RequantizedCachedFilterImpl(
      params, input_chw_data, filter_data, bias_data, output_multiplier,
      output_shift, output_data, output_depth_stride, scratch_data,
      scratch_size, filter_cache_key, true);
}

static Conv2DInt8Status Conv2DInt8RequantizedPreparedFilterImpl(
    const Conv2DInt8Params& params, const int8_t* input_data,
    const int8_t* packed_filter_data, int packed_filter_size,
    const Conv2DInt8PreparedFilter* prepared_filter, const int32_t* bias_data,
    const int32_t* output_multiplier, const int* output_shift,
    int8_t* output_data, int output_depth_stride, int8_t* scratch_data,
    int scratch_size, bool input_is_chw) {
  if (input_data == nullptr || packed_filter_data == nullptr ||
      prepared_filter == nullptr || output_multiplier == nullptr ||
      output_shift == nullptr || output_data == nullptr ||
      output_depth_stride < params.output_depth || !IsValidShape(params)) {
    return kConv2DInt8InvalidArgument;
  }
  if (!prepared_filter->valid ||
      packed_filter_size < prepared_filter->packed_filter_size) {
    return kConv2DInt8InvalidArgument;
  }

#if defined(LUNA_NPU)
  if (!SamePreparedFilterGeometry(params, prepared_filter->params)) {
    return kConv2DInt8InvalidArgument;
  }
  if (params.input_zero_point != 0 && prepared_filter->filter_sums == nullptr) {
    return kConv2DInt8InvalidArgument;
  }

  const int required_scratch_bytes =
      Conv2DInt8RequantizedPreparedScratchBytes(params);
  const int bias_bytes =
      params.output_depth * static_cast<int>(sizeof(int32_t));
  const bool luna_buffers_accessible =
      scratch_data != nullptr && scratch_size >= required_scratch_bytes &&
      IsInLunaSharedMemory(scratch_data, required_scratch_bytes) &&
      (!input_is_chw || IsInLunaSharedMemory(input_data, InputSize(params))) &&
      IsInLunaSharedMemory(packed_filter_data,
                           prepared_filter->packed_filter_size) &&
      (bias_data == nullptr || IsInLunaSharedMemory(bias_data, bias_bytes));
  const bool can_use_luna =
      IsConv2DInt8RequantizedSupportedByLuna(params) && luna_buffers_accessible;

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

    uint64_t phase_start = LunaReadCycle();
    if (!input_is_chw) {
      TransposeInputNhwcToChw(params, input_data,
                              const_cast<int8_t*>(input_chw));
      AddLunaKernelProfileSample(&g_internal_profile.input_transform,
                                 LunaReadCycle() - phase_start);
    }

    phase_start = LunaReadCycle();
    std::memset(output_accumulator_chw, 0,
                OutputSize(params) * sizeof(int32_t));
    AddLunaKernelProfileSample(&g_internal_profile.scratch_clear,
                               LunaReadCycle() - phase_start);

    phase_start = LunaReadCycle();
    conv_struct_t conv;
    PopulateConvStruct(params, bias_data != nullptr, &conv);
    AddLunaKernelProfileSample(&g_internal_profile.command_config,
                               LunaReadCycle() - phase_start);

    phase_start = LunaReadCycle();
    luna_cnn_static_para_t static_para;
    std::memset(&static_para, 0, sizeof(static_para));
    luna_split_conv_para_pack(&conv, &static_para, LUNA_CONV);
    AddLunaKernelProfileSample(&g_internal_profile.para_pack,
                               LunaReadCycle() - phase_start);

    phase_start = LunaReadCycle();
    const int32_t status = luna_conv2d_i8i8o32(
        const_cast<int8_t*>(input_chw), const_cast<int8_t*>(packed_filter_data),
        const_cast<int32_t*>(bias_data), output_accumulator_chw, &static_para);
    AddLunaKernelProfileSample(&g_internal_profile.hardware_call,
                               LunaReadCycle() - phase_start);
    if (status != 0) {
      return kConv2DInt8LunaError;
    }

    phase_start = LunaReadCycle();
    RequantizeOutputChwToNhwc(params, output_accumulator_chw, nullptr,
                              output_multiplier, output_shift,
                              prepared_filter->filter_sums, output_data,
                              output_depth_stride);
    AddLunaKernelProfileSample(&g_internal_profile.output_transform,
                               LunaReadCycle() - phase_start);
    return kConv2DInt8Ok;
  }
#endif

  return kConv2DInt8Fallback;
}

Conv2DInt8Status Conv2DInt8RequantizedPreparedFilter(
    const Conv2DInt8Params& params, const int8_t* input_data,
    const int8_t* packed_filter_data, int packed_filter_size,
    const Conv2DInt8PreparedFilter* prepared_filter, const int32_t* bias_data,
    const int32_t* output_multiplier, const int* output_shift,
    int8_t* output_data, int output_depth_stride, int8_t* scratch_data,
    int scratch_size) {
  return Conv2DInt8RequantizedPreparedFilterImpl(
      params, input_data, packed_filter_data, packed_filter_size,
      prepared_filter, bias_data, output_multiplier, output_shift, output_data,
      output_depth_stride, scratch_data, scratch_size, false);
}

Conv2DInt8Status Conv2DInt8RequantizedPreparedFilterChwInput(
    const Conv2DInt8Params& params, const int8_t* input_chw_data,
    const int8_t* packed_filter_data, int packed_filter_size,
    const Conv2DInt8PreparedFilter* prepared_filter, const int32_t* bias_data,
    const int32_t* output_multiplier, const int* output_shift,
    int8_t* output_data, int output_depth_stride, int8_t* scratch_data,
    int scratch_size) {
  return Conv2DInt8RequantizedPreparedFilterImpl(
      params, input_chw_data, packed_filter_data, packed_filter_size,
      prepared_filter, bias_data, output_multiplier, output_shift, output_data,
      output_depth_stride, scratch_data, scratch_size, true);
}

Conv2DInt8Status Conv2DInt8Requantized(
    const Conv2DInt8Params& params, const int8_t* input_data,
    const int8_t* filter_data, const int32_t* bias_data,
    const int32_t* output_multiplier, const int* output_shift,
    int8_t* output_data, int8_t* scratch_data, int scratch_size) {
  return Conv2DInt8RequantizedCachedFilter(
      params, input_data, filter_data, bias_data, output_multiplier,
      output_shift, output_data, params.output_depth, scratch_data,
      scratch_size, nullptr);
}

void ResetConv2DInt8InternalProfile() {
  ResetLunaKernelInternalProfile(&g_internal_profile);
#if defined(LUNA_NPU)
  g_prepared_filter_cache.valid = false;
  g_prepared_filter_cache.filter_sums_valid = false;
#endif
}

LunaKernelInternalProfile Conv2DInt8InternalProfile() {
  return g_internal_profile;
}

}  // namespace luna
}  // namespace tflite
