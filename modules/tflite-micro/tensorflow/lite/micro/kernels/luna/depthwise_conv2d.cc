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
#include "tensorflow/lite/micro/kernels/luna/depthwise_conv2d.h"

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
#include "tensorflow/lite/micro/kernels/luna/depthwise_conv2d_int8.h"
#include "tensorflow/lite/micro/kernels/luna/maximum_minimum.h"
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
constexpr int kDepthwiseInputTensor = 0;
constexpr int kDepthwiseWeightsTensor = 1;
constexpr int kDepthwiseBiasTensor = 2;
constexpr int kDepthwiseOutputTensor = 0;

struct DepthwiseConv2DKernelData {
  DepthwiseConv2DInt8Params params;
  int32_t* output_multiplier;
  int* output_shift;
  int input_bytes;
  int filter_bytes;
  int bias_bytes;
  int output_bytes;
  int scratch_bytes;
  int tile_output_depth;
  int tile_output_height;
  int tile_input_height;
  int tile_input_width;
  int tile_input_bytes;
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

int CeilDiv(int value, int divisor) { return (value + divisor - 1) / divisor; }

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

bool RangesOverlap(const void* lhs, int lhs_bytes, const void* rhs,
                   int rhs_bytes) {
  if (lhs == nullptr || rhs == nullptr || lhs_bytes <= 0 || rhs_bytes <= 0) {
    return false;
  }
  const uintptr_t lhs_begin = reinterpret_cast<uintptr_t>(lhs);
  const uintptr_t lhs_end = lhs_begin + static_cast<uintptr_t>(lhs_bytes);
  const uintptr_t rhs_begin = reinterpret_cast<uintptr_t>(rhs);
  const uintptr_t rhs_end = rhs_begin + static_cast<uintptr_t>(rhs_bytes);
  return lhs_begin < rhs_end && rhs_begin < lhs_end;
}

int EffectiveFilterHeight(const DepthwiseConv2DInt8Params& params) {
  return (params.filter_height - 1) * params.dilation_height + 1;
}

int EffectiveFilterWidth(const DepthwiseConv2DInt8Params& params) {
  return (params.filter_width - 1) * params.dilation_width + 1;
}

int TileInputHeight(const DepthwiseConv2DInt8Params& params,
                    int tile_output_height) {
  return (tile_output_height - 1) * params.stride_height +
         EffectiveFilterHeight(params);
}

int TileInputWidth(const DepthwiseConv2DInt8Params& params) {
  return (params.output_width - 1) * params.stride_width +
         EffectiveFilterWidth(params);
}

DepthwiseConv2DInt8Params TileParams(const DepthwiseConv2DKernelData& data,
                                     int tile_output_depth,
                                     int tile_output_height) {
  DepthwiseConv2DInt8Params params = data.params;
  params.input_depth = tile_output_depth;
  params.output_depth = tile_output_depth;
  params.output_height = tile_output_height;
  params.input_height = TileInputHeight(data.params, tile_output_height);
  params.input_width = TileInputWidth(data.params);
  params.pad_height = 0;
  params.pad_width = 0;
  return params;
}

int DepthwiseInputBytes(const DepthwiseConv2DInt8Params& params) {
  return params.batches * params.input_height * params.input_width *
         params.input_depth;
}

int DepthwiseFilterBytes(const DepthwiseConv2DInt8Params& params,
                         int output_depth) {
  return params.filter_height * params.filter_width * output_depth;
}

int DepthwiseBiasBytes(const DepthwiseConv2DKernelData& data,
                       int output_depth) {
  return data.has_bias ? output_depth * static_cast<int>(sizeof(int32_t)) : 0;
}

int DepthwiseOutputBytes(const DepthwiseConv2DInt8Params& params) {
  return params.batches * params.output_height * params.output_width *
         params.output_depth;
}

bool FitsSharedWorkspace(const DepthwiseConv2DKernelData& data,
                         int tile_output_depth, int tile_output_height) {
  int shared_offset = 0;
  uintptr_t unused = 0;
  const DepthwiseConv2DInt8Params tile_params =
      TileParams(data, tile_output_depth, tile_output_height);
  const int tile_input_bytes = DepthwiseInputBytes(tile_params);
  const int tile_filter_bytes =
      DepthwiseFilterBytes(data.params, tile_output_depth);
  const int tile_bias_bytes = DepthwiseBiasBytes(data, tile_output_depth);
  const int tile_output_bytes = DepthwiseOutputBytes(tile_params);
  const int tile_scratch_bytes =
      DepthwiseConv2DInt8RequantizedScratchBytes(tile_params);
  return AssignSharedRegion(tile_input_bytes, &shared_offset, &unused) &&
         AssignSharedRegion(tile_filter_bytes, &shared_offset, &unused) &&
         AssignSharedRegion(tile_bias_bytes, &shared_offset, &unused) &&
         AssignSharedRegion(tile_output_bytes, &shared_offset, &unused) &&
         AssignSharedRegion(tile_scratch_bytes, &shared_offset, &unused);
}

void FindTileShape(DepthwiseConv2DKernelData* data) {
  int best_output_depth = 0;
  int best_output_height = 0;
  int best_tile_count = 0;
  int best_area = 0;
  for (int output_depth = 1; output_depth <= data->params.output_depth;
       ++output_depth) {
    for (int output_height = 1; output_height <= data->params.output_height;
         ++output_height) {
      if (!FitsSharedWorkspace(*data, output_depth, output_height)) {
        continue;
      }
      const int tile_count = CeilDiv(data->params.output_depth, output_depth) *
                             CeilDiv(data->params.output_height, output_height);
      const int area = output_depth * output_height;
      if (best_tile_count == 0 || tile_count < best_tile_count ||
          (tile_count == best_tile_count && area > best_area) ||
          (tile_count == best_tile_count && area == best_area &&
           output_depth > best_output_depth)) {
        best_tile_count = tile_count;
        best_area = area;
        best_output_depth = output_depth;
        best_output_height = output_height;
      }
    }
  }

  data->tile_output_depth = best_output_depth;
  data->tile_output_height = best_output_height;
  data->tile_input_height =
      best_output_height > 0 ? TileInputHeight(data->params, best_output_height)
                             : 0;
  data->tile_input_width =
      best_output_height > 0 ? TileInputWidth(data->params) : 0;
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

bool IsDepthwiseShapeSupportedForTiling(
    const DepthwiseConv2DInt8Params& params) {
  const bool supported_stride =
      (params.stride_height == 1 && params.stride_width == 1) ||
      (params.stride_height == 2 && params.stride_width == 2);
  return params.batches == 1 && params.depth_multiplier == 1 &&
         params.filter_height == 3 && params.filter_width == 3 &&
         supported_stride && params.dilation_height == 1 &&
         params.dilation_width == 1;
}

bool IsIdentityPerChannelQuantization(const int32_t* output_multiplier,
                                      const int* output_shift,
                                      int output_depth) {
  if (output_multiplier == nullptr || output_shift == nullptr) {
    return false;
  }

  for (int i = 0; i < output_depth; ++i) {
    if (!IsIdentityQuantization(output_multiplier[i], output_shift[i])) {
      return false;
    }
  }
  return true;
}

TfLiteStatus PopulatePerChannelQuantization(
    TfLiteContext* context, const TfLiteTensor* input,
    const TfLiteTensor* filter, const TfLiteTensor* output, int output_depth,
    int32_t* output_multiplier, int* output_shift) {
  TF_LITE_ENSURE_EQ(context, filter->quantization.type,
                    kTfLiteAffineQuantization);
  const auto* affine_quantization =
      static_cast<TfLiteAffineQuantization*>(filter->quantization.params);
  TF_LITE_ENSURE(context, affine_quantization != nullptr);
  TF_LITE_ENSURE(context, affine_quantization->scale != nullptr);
  TF_LITE_ENSURE(context, affine_quantization->scale->size == 1 ||
                              affine_quantization->scale->size == output_depth);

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

int Offset4D(int height, int width, int depth, int batch, int y, int x,
             int channel) {
  return ((batch * height + y) * width + x) * depth + channel;
}

void CopyInputTile(const DepthwiseConv2DInt8Params& params,
                   const int8_t* input_data, int output_y_start,
                   int channel_start, int tile_input_height,
                   int tile_input_width, int tile_output_depth,
                   int8_t* tile_input) {
  const int input_y_start =
      output_y_start * params.stride_height - params.pad_height;
  const int input_x_start = -params.pad_width;
  const int tile_pixel_stride = tile_output_depth;
  const int tile_row_bytes = tile_input_width * tile_pixel_stride;
  const int valid_tile_x_begin = std::max(0, -input_x_start);
  const int valid_tile_x_end =
      std::min(tile_input_width, params.input_width - input_x_start);
  const int valid_pixels =
      std::max(0, valid_tile_x_end - valid_tile_x_begin);
  const int left_padding_bytes = valid_tile_x_begin * tile_pixel_stride;
  const int right_padding_bytes =
      (tile_input_width - valid_tile_x_end) * tile_pixel_stride;
  const int8_t padding_value = static_cast<int8_t>(params.input_zero_point);
  for (int batch = 0; batch < params.batches; ++batch) {
    for (int tile_y = 0; tile_y < tile_input_height; ++tile_y) {
      const int source_y = input_y_start + tile_y;
      int8_t* const tile_row =
          tile_input + (batch * tile_input_height + tile_y) * tile_row_bytes;
      if (source_y < 0 || source_y >= params.input_height ||
          valid_pixels == 0) {
        std::memset(tile_row, padding_value, tile_row_bytes);
        continue;
      }

      if (left_padding_bytes > 0) {
        std::memset(tile_row, padding_value, left_padding_bytes);
      }

      int8_t* const valid_target = tile_row + left_padding_bytes;
      const int source_x_begin = input_x_start + valid_tile_x_begin;
      if (tile_output_depth == params.input_depth && channel_start == 0) {
        const int input_offset = Offset4D(
            params.input_height, params.input_width, params.input_depth, batch,
            source_y, source_x_begin, 0);
        std::memcpy(valid_target, input_data + input_offset,
                    valid_pixels * tile_output_depth);
      } else {
        for (int tile_x = valid_tile_x_begin; tile_x < valid_tile_x_end;
             ++tile_x) {
          const int source_x = input_x_start + tile_x;
          const int input_offset = Offset4D(
              params.input_height, params.input_width, params.input_depth,
              batch, source_y, source_x, channel_start);
          std::memcpy(tile_row + tile_x * tile_pixel_stride,
                      input_data + input_offset, tile_output_depth);
        }
      }

      if (right_padding_bytes > 0) {
        std::memset(tile_row + valid_tile_x_end * tile_pixel_stride,
                    padding_value, right_padding_bytes);
      }
    }
  }
}

void CopyFilterTile(const DepthwiseConv2DInt8Params& params,
                    const int8_t* filter_data, int channel_start,
                    int tile_output_depth, int8_t* tile_filter) {
  for (int filter_y = 0; filter_y < params.filter_height; ++filter_y) {
    for (int filter_x = 0; filter_x < params.filter_width; ++filter_x) {
      const int full_offset =
          ((filter_y * params.filter_width + filter_x) * params.output_depth) +
          channel_start;
      const int tile_offset =
          (filter_y * params.filter_width + filter_x) * tile_output_depth;
      std::memcpy(tile_filter + tile_offset, filter_data + full_offset,
                  tile_output_depth);
    }
  }
}

void CopyOutputTile(const DepthwiseConv2DInt8Params& params,
                    const int8_t* tile_output, int output_y_start,
                    int channel_start, int tile_output_height,
                    int tile_output_depth, int8_t* output_data) {
  for (int batch = 0; batch < params.batches; ++batch) {
    for (int out_y = 0; out_y < tile_output_height; ++out_y) {
      for (int out_x = 0; out_x < params.output_width; ++out_x) {
        const int full_offset = Offset4D(
            params.output_height, params.output_width, params.output_depth,
            batch, output_y_start + out_y, out_x, channel_start);
        const int tile_offset =
            ((batch * tile_output_height + out_y) * params.output_width +
             out_x) *
            tile_output_depth;
        std::memcpy(output_data + full_offset, tile_output + tile_offset,
                    tile_output_depth);
      }
    }
  }
}

void DepthwiseConv2DReferencePerChannel(const DepthwiseConv2DKernelData& data,
                                        const int8_t* input_data,
                                        const int8_t* filter_data,
                                        const int32_t* bias_data,
                                        int8_t* output_data) {
  const DepthwiseConv2DInt8Params& params = data.params;
  for (int batch = 0; batch < params.batches; ++batch) {
    for (int out_y = 0; out_y < params.output_height; ++out_y) {
      const int in_y_origin = out_y * params.stride_height - params.pad_height;
      for (int out_x = 0; out_x < params.output_width; ++out_x) {
        const int in_x_origin = out_x * params.stride_width - params.pad_width;
        for (int in_channel = 0; in_channel < params.input_depth;
             ++in_channel) {
          for (int m = 0; m < params.depth_multiplier; ++m) {
            const int output_channel = in_channel * params.depth_multiplier + m;
            int32_t acc = bias_data == nullptr ? 0 : bias_data[output_channel];
            for (int filter_y = 0; filter_y < params.filter_height;
                 ++filter_y) {
              const int in_y = in_y_origin + params.dilation_height * filter_y;
              for (int filter_x = 0; filter_x < params.filter_width;
                   ++filter_x) {
                const int in_x = in_x_origin + params.dilation_width * filter_x;
                if (in_y < 0 || in_y >= params.input_height || in_x < 0 ||
                    in_x >= params.input_width) {
                  continue;
                }
                const int32_t input_value =
                    input_data[Offset4D(params.input_height, params.input_width,
                                        params.input_depth, batch, in_y, in_x,
                                        in_channel)] -
                    params.input_zero_point;
                const int32_t filter_value =
                    filter_data[((filter_y * params.filter_width + filter_x) *
                                 params.output_depth) +
                                output_channel] -
                    params.filter_zero_point;
                acc += input_value * filter_value;
              }
            }
            acc = MultiplyByQuantizedMultiplier(
                acc, data.output_multiplier[output_channel],
                data.output_shift[output_channel]);
            acc += params.output_zero_point;
            acc = std::max(acc, params.activation_min);
            acc = std::min(acc, params.activation_max);
            output_data[Offset4D(params.output_height, params.output_width,
                                 params.output_depth, batch, out_y, out_x,
                                 output_channel)] = static_cast<int8_t>(acc);
          }
        }
      }
    }
  }
}

int ComputePaddingBefore(TfLitePadding padding, int input_size, int output_size,
                         int filter_size, int stride, int dilation) {
  if (padding == kTfLitePaddingValid) {
    return 0;
  }

  const int effective_filter_size = (filter_size - 1) * dilation + 1;
  const int total_padding = std::max(
      0, (output_size - 1) * stride + effective_filter_size - input_size);
  return total_padding / 2;
}

bool HasSymmetricPadding(TfLitePadding padding, int input_size, int output_size,
                         int filter_size, int stride, int dilation) {
  if (padding == kTfLitePaddingValid) {
    return true;
  }

  const int effective_filter_size = (filter_size - 1) * dilation + 1;
  const int total_padding = std::max(
      0, (output_size - 1) * stride + effective_filter_size - input_size);
  return (total_padding % 2) == 0;
}

void* DepthwiseConv2DInit(TfLiteContext* context, const char*, size_t) {
  TFLITE_DCHECK(context->AllocatePersistentBuffer != nullptr);
  void* buffer = context->AllocatePersistentBuffer(
      context, sizeof(DepthwiseConv2DKernelData));
  if (buffer != nullptr) {
    std::memset(buffer, 0, sizeof(DepthwiseConv2DKernelData));
  }
  return buffer;
}

TfLiteStatus DepthwiseConv2DPrepare(TfLiteContext* context, TfLiteNode* node) {
  MicroContext* micro_context = GetMicroContext(context);
  TF_LITE_ENSURE(context, node->user_data != nullptr);
  TF_LITE_ENSURE(context, node->builtin_data != nullptr);
  auto* data = static_cast<DepthwiseConv2DKernelData*>(node->user_data);
  const auto* dw_params =
      static_cast<const TfLiteDepthwiseConvParams*>(node->builtin_data);

  TfLiteTensor* input =
      micro_context->AllocateTempInputTensor(node, kDepthwiseInputTensor);
  TF_LITE_ENSURE(context, input != nullptr);
  TfLiteTensor* filter =
      micro_context->AllocateTempInputTensor(node, kDepthwiseWeightsTensor);
  TF_LITE_ENSURE(context, filter != nullptr);
  TfLiteTensor* bias =
      micro_context->AllocateTempInputTensor(node, kDepthwiseBiasTensor);
  TfLiteTensor* output =
      micro_context->AllocateTempOutputTensor(node, kDepthwiseOutputTensor);
  TF_LITE_ENSURE(context, output != nullptr);

  TF_LITE_ENSURE_EQ(context, input->type, kTfLiteInt8);
  TF_LITE_ENSURE_EQ(context, filter->type, kTfLiteInt8);
  TF_LITE_ENSURE_EQ(context, output->type, kTfLiteInt8);
  if (bias != nullptr) {
    TF_LITE_ENSURE_EQ(context, bias->type, kTfLiteInt32);
  }
  TF_LITE_ENSURE_EQ(context, input->dims->size, 4);
  TF_LITE_ENSURE_EQ(context, filter->dims->size, 4);
  TF_LITE_ENSURE_EQ(context, output->dims->size, 4);
  TF_LITE_ENSURE(context, dw_params->padding == kTfLitePaddingValid ||
                              dw_params->padding == kTfLitePaddingSame);

  data->params.input_zero_point = input->params.zero_point;
  data->params.filter_zero_point = filter->params.zero_point;
  data->params.output_zero_point = output->params.zero_point;
  data->params.output_right_shift = 0;
  TF_LITE_ENSURE(context,
                 PopulateInt8ActivationRange(dw_params->activation, output,
                                             &data->params.activation_min,
                                             &data->params.activation_max));
  data->params.batches = input->dims->data[0];
  data->params.input_height = input->dims->data[1];
  data->params.input_width = input->dims->data[2];
  data->params.input_depth = input->dims->data[3];
  data->params.filter_height = filter->dims->data[1];
  data->params.filter_width = filter->dims->data[2];
  data->params.output_depth = filter->dims->data[3];
  data->params.depth_multiplier =
      data->params.output_depth / data->params.input_depth;
  TF_LITE_ENSURE_EQ(context, data->params.output_depth,
                    data->params.input_depth * data->params.depth_multiplier);
  data->params.output_height = output->dims->data[1];
  data->params.output_width = output->dims->data[2];
  TF_LITE_ENSURE_EQ(context, output->dims->data[0], data->params.batches);
  TF_LITE_ENSURE_EQ(context, output->dims->data[3], data->params.output_depth);
  data->params.stride_height = dw_params->stride_height;
  data->params.stride_width = dw_params->stride_width;
  data->params.dilation_height = dw_params->dilation_height_factor;
  data->params.dilation_width = dw_params->dilation_width_factor;
  TF_LITE_ENSURE(context,
                 HasSymmetricPadding(
                     dw_params->padding, data->params.input_height,
                     data->params.output_height, data->params.filter_height,
                     data->params.stride_height, data->params.dilation_height));
  TF_LITE_ENSURE(context,
                 HasSymmetricPadding(
                     dw_params->padding, data->params.input_width,
                     data->params.output_width, data->params.filter_width,
                     data->params.stride_width, data->params.dilation_width));
  data->params.pad_height = ComputePaddingBefore(
      dw_params->padding, data->params.input_height, data->params.output_height,
      data->params.filter_height, data->params.stride_height,
      data->params.dilation_height);
  data->params.pad_width = ComputePaddingBefore(
      dw_params->padding, data->params.input_width, data->params.output_width,
      data->params.filter_width, data->params.stride_width,
      data->params.dilation_width);

  data->input_bytes =
      ElementCount(input->dims) * static_cast<int>(sizeof(int8_t));
  data->filter_bytes =
      ElementCount(filter->dims) * static_cast<int>(sizeof(int8_t));
  data->bias_bytes = bias == nullptr ? 0
                                     : data->params.output_depth *
                                           static_cast<int>(sizeof(int32_t));
  data->output_bytes =
      ElementCount(output->dims) * static_cast<int>(sizeof(int8_t));
  data->has_bias = bias != nullptr;

  if (data->has_bias) {
    TF_LITE_ENSURE_EQ(context, ElementCount(bias->dims),
                      data->params.output_depth);
  }

  data->output_multiplier =
      static_cast<int32_t*>(context->AllocatePersistentBuffer(
          context, data->params.output_depth * sizeof(int32_t)));
  data->output_shift = static_cast<int*>(context->AllocatePersistentBuffer(
      context, data->params.output_depth * sizeof(int)));
  TF_LITE_ENSURE(context, data->output_multiplier != nullptr);
  TF_LITE_ENSURE(context, data->output_shift != nullptr);
  TF_LITE_ENSURE_STATUS(PopulatePerChannelQuantization(
      context, input, filter, output, data->params.output_depth,
      data->output_multiplier, data->output_shift));

  data->can_use_luna =
      data->has_bias && IsDepthwiseShapeSupportedForTiling(data->params) &&
      FilterZeroPointsAreZero(filter, data->params.output_depth);
  if (data->can_use_luna) {
    FindTileShape(data);
  }
  data->can_use_luna = data->tile_output_depth > 0;
  if (data->can_use_luna) {
    const DepthwiseConv2DInt8Params tile_params =
        TileParams(*data, data->tile_output_depth, data->tile_output_height);
    data->tile_input_bytes = DepthwiseInputBytes(tile_params);
    data->tile_filter_bytes =
        DepthwiseFilterBytes(data->params, data->tile_output_depth);
    data->tile_bias_bytes = DepthwiseBiasBytes(*data, data->tile_output_depth);
    data->tile_output_bytes = DepthwiseOutputBytes(tile_params);
    data->scratch_bytes =
        DepthwiseConv2DInt8RequantizedScratchBytes(tile_params);
  } else {
    data->tile_output_depth = 0;
    data->tile_output_height = 0;
    data->tile_input_height = 0;
    data->tile_input_width = 0;
    data->tile_input_bytes = 0;
    data->tile_filter_bytes = 0;
    data->tile_bias_bytes = 0;
    data->tile_output_bytes = 0;
    data->scratch_bytes = 0;
  }

  micro_context->DeallocateTempTfLiteTensor(input);
  micro_context->DeallocateTempTfLiteTensor(filter);
  if (bias != nullptr) {
    micro_context->DeallocateTempTfLiteTensor(bias);
  }
  micro_context->DeallocateTempTfLiteTensor(output);
  return kTfLiteOk;
}

TfLiteStatus DepthwiseConv2DEval(TfLiteContext* context, TfLiteNode* node) {
  const auto* data =
      static_cast<const DepthwiseConv2DKernelData*>(node->user_data);
  TF_LITE_ENSURE(context, data != nullptr);

  const TfLiteEvalTensor* input =
      tflite::micro::GetEvalInput(context, node, kDepthwiseInputTensor);
  const TfLiteEvalTensor* filter =
      tflite::micro::GetEvalInput(context, node, kDepthwiseWeightsTensor);
  const TfLiteEvalTensor* bias =
      tflite::micro::GetEvalInput(context, node, kDepthwiseBiasTensor);
  TfLiteEvalTensor* output =
      tflite::micro::GetEvalOutput(context, node, kDepthwiseOutputTensor);
  TF_LITE_ENSURE(context, input != nullptr);
  TF_LITE_ENSURE(context, filter != nullptr);
  TF_LITE_ENSURE(context, output != nullptr);

  const int8_t* input_data = tflite::micro::GetTensorData<int8_t>(input);
  const int8_t* filter_data = tflite::micro::GetTensorData<int8_t>(filter);
  const int32_t* bias_data =
      tflite::micro::GetOptionalTensorData<int32_t>(bias);
  int8_t* output_data = tflite::micro::GetTensorData<int8_t>(output);
  DepthwiseConv2DInt8Params effective_params = data->params;
  const int source_output_tensor_index =
      node->outputs->data[kDepthwiseOutputTensor];
  bool has_fused_minimum_output = false;
  bool fused_minimum_direct_output = false;

  if (data->can_use_luna) {
    MinimumInt8FusionInfo fusion_info;
    if (FindMinimumInt8FusedOutput(context, source_output_tensor_index,
                                   &fusion_info)) {
      TfLiteEvalTensor* fused_output = GetMicroContext(context)->GetEvalTensor(
          fusion_info.output_tensor_index);
      TF_LITE_ENSURE(context, fused_output != nullptr);
      int8_t* fused_output_data =
          tflite::micro::GetTensorData<int8_t>(fused_output);
      if (fused_output_data != nullptr &&
          !RangesOverlap(fused_output_data, data->output_bytes, input_data,
                         data->input_bytes) &&
          !RangesOverlap(fused_output_data, data->output_bytes, filter_data,
                         data->filter_bytes) &&
          !RangesOverlap(fused_output_data, data->output_bytes, bias_data,
                         data->bias_bytes)) {
        output_data = fused_output_data;
        fused_minimum_direct_output = true;
      }
      effective_params.activation_max =
          std::min(effective_params.activation_max, fusion_info.activation_max);
      has_fused_minimum_output = true;
    }
  }

  if (data->can_use_luna) {
    const uint64_t profile_start = LunaReadCycle();
    int shared_offset = 0;
    uintptr_t input_address = 0;
    uintptr_t filter_address = 0;
    uintptr_t bias_address = 0;
    uintptr_t output_address = 0;
    uintptr_t scratch_address = 0;
    const bool shared_ok =
        AssignSharedRegion(data->tile_input_bytes, &shared_offset,
                           &input_address) &&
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

    uint64_t phase_start = 0;
    for (int channel_start = 0; channel_start < effective_params.output_depth;
         channel_start += data->tile_output_depth) {
      const int current_output_depth =
          std::min(data->tile_output_depth,
                   effective_params.output_depth - channel_start);
      const int bias_tile_bytes =
          DepthwiseBiasBytes(*data, current_output_depth);

      phase_start = LunaReadCycle();
      CopyFilterTile(data->params, filter_data, channel_start,
                     current_output_depth, shared_filter);
      AddLunaKernelProfileSample(&g_luna_breakdown.filter_copy,
                                 LunaReadCycle() - phase_start);

      phase_start = LunaReadCycle();
      std::memcpy(shared_bias, bias_data + channel_start, bias_tile_bytes);
      if (effective_params.input_zero_point != 0) {
        const int filter_plane_size = effective_params.filter_height *
                                      effective_params.filter_width;
        for (int channel = 0; channel < current_output_depth; ++channel) {
          int32_t filter_sum = 0;
          for (int filter_position = 0; filter_position < filter_plane_size;
               ++filter_position) {
            filter_sum +=
                shared_filter[filter_position * current_output_depth + channel];
          }
          shared_bias[channel] -=
              effective_params.input_zero_point * filter_sum;
        }
      }
      AddLunaKernelProfileSample(&g_luna_breakdown.bias_copy,
                                 LunaReadCycle() - phase_start);

      for (int output_y_start = 0;
           output_y_start < effective_params.output_height;
           output_y_start += data->tile_output_height) {
        const int current_output_height =
            std::min(data->tile_output_height,
                     effective_params.output_height - output_y_start);
        const int current_input_height =
            TileInputHeight(effective_params, current_output_height);
        DepthwiseConv2DInt8Params tile_params =
            TileParams(*data, current_output_depth, current_output_height);
        tile_params.activation_max = effective_params.activation_max;
        tile_params.input_zero_point = 0;

        phase_start = LunaReadCycle();
        CopyInputTile(data->params, input_data, output_y_start, channel_start,
                      current_input_height, data->tile_input_width,
                      current_output_depth, shared_input);
        AddLunaKernelProfileSample(&g_luna_breakdown.input_copy,
                                   LunaReadCycle() - phase_start);

        phase_start = LunaReadCycle();
        const DepthwiseConv2DInt8Status status =
            DepthwiseConv2DInt8RequantizedCachedFilter(
                tile_params, shared_input, shared_filter, shared_bias,
                data->output_multiplier + channel_start,
                data->output_shift + channel_start, shared_output,
                tile_params.output_depth, shared_scratch, data->scratch_bytes,
                filter_data + channel_start);
        AddLunaKernelProfileSample(&g_luna_breakdown.luna_call,
                                   LunaReadCycle() - phase_start);
        if (status != kDepthwiseConv2DInt8Ok) {
          MicroPrintf("LUNA depthwise_conv2d_int8 failed: %d",
                      static_cast<int>(status));
          return kTfLiteError;
        }

        phase_start = LunaReadCycle();
        CopyOutputTile(data->params, shared_output, output_y_start,
                       channel_start, current_output_height,
                       current_output_depth, output_data);
        AddLunaKernelProfileSample(&g_luna_breakdown.output_copy,
                                   LunaReadCycle() - phase_start);
      }
    }

    AddLunaKernelProfileSample(&g_luna_profile,
                               LunaReadCycle() - profile_start);
    if (has_fused_minimum_output) {
      MarkMinimumInt8FusedOutputProduced(context, source_output_tensor_index,
                                         fused_minimum_direct_output);
    }
    return kTfLiteOk;
  }

  const uint64_t profile_start = LunaReadCycle();
  DepthwiseConv2DReferencePerChannel(*data, input_data, filter_data, bias_data,
                                     output_data);
  AddLunaKernelProfileSample(&g_fallback_profile,
                             LunaReadCycle() - profile_start);
  return kTfLiteOk;
}

}  // namespace

TFLMRegistration Register_DEPTHWISE_CONV_2D_INT8() {
  return tflite::micro::RegisterOp(DepthwiseConv2DInit, DepthwiseConv2DPrepare,
                                   DepthwiseConv2DEval);
}

void ResetDepthwiseConv2DInt8KernelStats() {
  ResetLunaKernelProfileStats(&g_luna_profile);
  ResetLunaKernelProfileStats(&g_fallback_profile);
  ResetLunaKernelProfileBreakdown(&g_luna_breakdown);
  ResetDepthwiseConv2DInt8InternalProfile();
}

int DepthwiseConv2DInt8LunaEvalCount() { return g_luna_profile.eval_count; }

int DepthwiseConv2DInt8FallbackEvalCount() {
  return g_fallback_profile.eval_count;
}

LunaKernelProfileStats DepthwiseConv2DInt8LunaProfile() {
  return g_luna_profile;
}

LunaKernelProfileStats DepthwiseConv2DInt8FallbackProfile() {
  return g_fallback_profile;
}

LunaKernelProfileBreakdown DepthwiseConv2DInt8LunaBreakdown() {
  return g_luna_breakdown;
}

}  // namespace luna
}  // namespace tflite
