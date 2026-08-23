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
#include "tensorflow/lite/micro/kernels/luna/conv2d.h"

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
#include "tensorflow/lite/micro/kernels/luna/conv2d_int8.h"
#include "tensorflow/lite/micro/kernels/luna/maximum_minimum.h"
#include "tensorflow/lite/micro/kernels/luna/memory_config.h"
#include "tensorflow/lite/micro/kernels/luna/quantization_utils.h"
#include "tensorflow/lite/micro/micro_context.h"
#include "tensorflow/lite/micro/micro_log.h"

#if defined(LUNA_NPU)
extern "C" {
#include "luna/luna_matrix_math.h"
}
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
constexpr int kConvInputTensor = 0;
constexpr int kConvWeightsTensor = 1;
constexpr int kConvBiasTensor = 2;
constexpr int kConvOutputTensor = 0;
#ifndef TFLITE_LUNA_CONV_PREPARED_FILTER_BUDGET_BYTES
#define TFLITE_LUNA_CONV_PREPARED_FILTER_BUDGET_BYTES (1024 * 1024)
#endif
constexpr int kPreparedFilterPersistentBudgetBytes =
    TFLITE_LUNA_CONV_PREPARED_FILTER_BUDGET_BYTES;

struct Conv2DKernelData {
  Conv2DInt8Params params;
  Conv2DInt8PreparedFilter* prepared_filters;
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
  int tile_input_bytes;
  int tile_filter_bytes;
  int tile_bias_bytes;
  int prepared_filter_count;
  bool has_bias;
  bool can_use_luna;
  bool use_prepared_filters;
};

LunaKernelProfileStats g_luna_profile;
LunaKernelProfileStats g_fallback_profile;
LunaKernelProfileBreakdown g_luna_breakdown;
int g_prepared_filter_persistent_bytes;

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

int EffectiveFilterHeight(const Conv2DInt8Params& params) {
  return (params.filter_height - 1) * params.dilation_height + 1;
}

int TileInputHeight(const Conv2DInt8Params& params, int tile_output_height) {
  return (tile_output_height - 1) * params.stride_height +
         EffectiveFilterHeight(params);
}

Conv2DInt8Params TileParams(const Conv2DKernelData& data, int tile_output_depth,
                            int tile_output_height) {
  Conv2DInt8Params params = data.params;
  params.output_depth = tile_output_depth;
  params.output_height = tile_output_height;
  params.input_height = TileInputHeight(data.params, tile_output_height);
  return params;
}

int ConvInputBytes(const Conv2DInt8Params& params) {
  return params.batches * params.input_height * params.input_width *
         params.input_depth;
}

int ConvFilterBytes(const Conv2DInt8Params& params, int output_depth) {
  return output_depth * params.input_depth * params.filter_height *
         params.filter_width;
}

int ConvBiasBytes(const Conv2DKernelData& data, int output_depth) {
  return data.has_bias ? output_depth * static_cast<int>(sizeof(int32_t)) : 0;
}

int ConvPreparedFilterBytes(const Conv2DInt8Params& params) {
  return AlignUp(Conv2DInt8PackedFilterBytes(params), kTensorAlignment) +
         AlignUp(Conv2DInt8FilterSumsBytes(params), kTensorAlignment);
}

bool FitsSharedWorkspace(const Conv2DKernelData& data, int tile_output_depth,
                         int tile_output_height) {
  int shared_offset = 0;
  uintptr_t unused = 0;
  const Conv2DInt8Params tile_params =
      TileParams(data, tile_output_depth, tile_output_height);
  const int tile_input_bytes = ConvInputBytes(tile_params);
  const int tile_filter_bytes = ConvFilterBytes(data.params, tile_output_depth);
  const int tile_bias_bytes = ConvBiasBytes(data, tile_output_depth);
  const int tile_scratch_bytes = Conv2DInt8RequantizedScratchBytes(tile_params);
  return AssignSharedRegion(tile_input_bytes, &shared_offset, &unused) &&
         AssignSharedRegion(tile_filter_bytes, &shared_offset, &unused) &&
         AssignSharedRegion(tile_bias_bytes, &shared_offset, &unused) &&
         AssignSharedRegion(tile_scratch_bytes, &shared_offset, &unused);
}

bool TryPrepareFilterTiles(TfLiteContext* context, Conv2DKernelData* data,
                           const int8_t* filter_data) {
  if (!data->can_use_luna || filter_data == nullptr ||
      data->tile_output_depth <= 0) {
    return false;
  }

  const int filter_depth_stride = data->params.input_depth *
                                  data->params.filter_height *
                                  data->params.filter_width;
  const int filter_count =
      CeilDiv(data->params.output_depth, data->tile_output_depth);
  int required_bytes =
      AlignUp(filter_count * static_cast<int>(sizeof(Conv2DInt8PreparedFilter)),
              kTensorAlignment);
  for (int tile_start = 0; tile_start < data->params.output_depth;
       tile_start += data->tile_output_depth) {
    const int current_output_depth = std::min(
        data->tile_output_depth, data->params.output_depth - tile_start);
    const Conv2DInt8Params tile_params =
        TileParams(*data, current_output_depth, data->tile_output_height);
    required_bytes += ConvPreparedFilterBytes(tile_params);
  }
  if (required_bytes <= 0 ||
      g_prepared_filter_persistent_bytes + required_bytes >
          kPreparedFilterPersistentBudgetBytes) {
    return false;
  }

  auto* storage = static_cast<int8_t*>(
      context->AllocatePersistentBuffer(context, required_bytes));
  if (storage == nullptr) {
    return false;
  }
  int storage_offset = 0;
  auto* prepared_filters =
      reinterpret_cast<Conv2DInt8PreparedFilter*>(storage + storage_offset);
  storage_offset +=
      AlignUp(filter_count * static_cast<int>(sizeof(Conv2DInt8PreparedFilter)),
              kTensorAlignment);
  std::memset(prepared_filters, 0,
              filter_count * sizeof(Conv2DInt8PreparedFilter));

  int filter_index = 0;
  for (int tile_start = 0; tile_start < data->params.output_depth;
       tile_start += data->tile_output_depth, ++filter_index) {
    const int current_output_depth = std::min(
        data->tile_output_depth, data->params.output_depth - tile_start);
    const Conv2DInt8Params tile_params =
        TileParams(*data, current_output_depth, data->tile_output_height);
    const int packed_filter_bytes = Conv2DInt8PackedFilterBytes(tile_params);
    const int filter_sums_bytes = Conv2DInt8FilterSumsBytes(tile_params);
    auto* packed_filter = reinterpret_cast<int8_t*>(storage + storage_offset);
    storage_offset += AlignUp(packed_filter_bytes, kTensorAlignment);
    auto* filter_sums =
        filter_sums_bytes == 0
            ? nullptr
            : reinterpret_cast<int32_t*>(storage + storage_offset);
    storage_offset += AlignUp(filter_sums_bytes, kTensorAlignment);

    const Conv2DInt8Status status = Conv2DInt8PrepareFilter(
        tile_params, filter_data + tile_start * filter_depth_stride,
        data->has_bias, &prepared_filters[filter_index], packed_filter,
        packed_filter_bytes, filter_sums,
        filter_sums_bytes / static_cast<int>(sizeof(int32_t)));
    if (status != kConv2DInt8Ok) {
      return false;
    }
  }

  data->prepared_filters = prepared_filters;
  data->prepared_filter_count = filter_count;
  data->use_prepared_filters = true;
  g_prepared_filter_persistent_bytes += required_bytes;
  return true;
}

void FindTileShape(Conv2DKernelData* data) {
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

int Offset4D(int height, int width, int depth, int batch, int y, int x,
             int channel) {
  return ((batch * height + y) * width + x) * depth + channel;
}

void CopyInputTile(const Conv2DInt8Params& params, const int8_t* input_data,
                   int input_y_start, int input_height, int8_t* tile_input) {
  const int row_bytes = params.input_width * params.input_depth;
  for (int batch = 0; batch < params.batches; ++batch) {
    const int8_t* source =
        input_data +
        ((batch * params.input_height + input_y_start) * row_bytes);
    int8_t* target = tile_input + batch * input_height * row_bytes;
    std::memcpy(target, source, input_height * row_bytes);
  }
}

void CopyInputTileToChw(const Conv2DInt8Params& params,
                        const int8_t* input_data, int input_y_start,
                        int input_height, int8_t* staging_buffer,
                        int staging_buffer_size, int8_t* tile_input_chw) {
  const int input_plane_size = input_height * params.input_width;
  const int row_bytes = params.input_width * params.input_depth;
  for (int batch = 0; batch < params.batches; ++batch) {
    const int8_t* source_tile =
        input_data +
        ((batch * params.input_height + input_y_start) * row_bytes);
    int8_t* batch_chw =
        tile_input_chw + batch * params.input_depth * input_plane_size;
#if defined(LUNA_NPU)
    const int input_bytes = input_plane_size * params.input_depth;
    if (staging_buffer != nullptr && staging_buffer_size >= input_bytes) {
      std::memcpy(staging_buffer, source_tile, input_bytes);
      if (luna_split_mat_trans_i8o8(staging_buffer, batch_chw,
                                    input_plane_size,
                                    params.input_depth) == 0) {
        continue;
      }
    }
#endif
    constexpr int kSpatialBlockSize = 32;
    if ((params.input_depth & 3) == 0 &&
        (reinterpret_cast<uintptr_t>(source_tile) & 3) == 0) {
      for (int block_start = 0; block_start < input_plane_size;
           block_start += kSpatialBlockSize) {
        const int block_size =
            std::min(kSpatialBlockSize, input_plane_size - block_start);
        for (int channel = 0; channel < params.input_depth; channel += 4) {
          const int8_t* source =
              source_tile + block_start * params.input_depth + channel;
          int8_t* target0 =
              batch_chw + channel * input_plane_size + block_start;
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
      continue;
    }

    for (int block_start = 0; block_start < input_plane_size;
         block_start += kSpatialBlockSize) {
      const int block_size =
          std::min(kSpatialBlockSize, input_plane_size - block_start);
      for (int channel = 0; channel < params.input_depth; ++channel) {
        const int8_t* source =
            source_tile + block_start * params.input_depth + channel;
        int8_t* target =
            batch_chw + channel * input_plane_size + block_start;
        for (int i = 0; i < block_size; ++i) {
          target[i] = *source;
          source += params.input_depth;
        }
      }
    }
  }
}

void Conv2DReferencePerChannel(const Conv2DKernelData& data,
                               const int8_t* input_data,
                               const int8_t* filter_data,
                               const int32_t* bias_data, int8_t* output_data) {
  const Conv2DInt8Params& params = data.params;
  for (int batch = 0; batch < params.batches; ++batch) {
    for (int out_y = 0; out_y < params.output_height; ++out_y) {
      const int in_y_origin = out_y * params.stride_height - params.pad_height;
      for (int out_x = 0; out_x < params.output_width; ++out_x) {
        const int in_x_origin = out_x * params.stride_width - params.pad_width;
        for (int out_channel = 0; out_channel < params.output_depth;
             ++out_channel) {
          int32_t acc = bias_data == nullptr ? 0 : bias_data[out_channel];
          for (int filter_y = 0; filter_y < params.filter_height; ++filter_y) {
            const int in_y = in_y_origin + params.dilation_height * filter_y;
            for (int filter_x = 0; filter_x < params.filter_width; ++filter_x) {
              const int in_x = in_x_origin + params.dilation_width * filter_x;
              if (in_y < 0 || in_y >= params.input_height || in_x < 0 ||
                  in_x >= params.input_width) {
                continue;
              }
              for (int in_channel = 0; in_channel < params.input_depth;
                   ++in_channel) {
                const int32_t input_value =
                    input_data[Offset4D(params.input_height, params.input_width,
                                        params.input_depth, batch, in_y, in_x,
                                        in_channel)] -
                    params.input_zero_point;
                const int32_t filter_value =
                    filter_data[((out_channel * params.filter_height +
                                  filter_y) *
                                     params.filter_width +
                                 filter_x) *
                                    params.input_depth +
                                in_channel] -
                    params.filter_zero_point;
                acc += input_value * filter_value;
              }
            }
          }
          acc = MultiplyByQuantizedMultiplier(
              acc, data.output_multiplier[out_channel],
              data.output_shift[out_channel]);
          acc += params.output_zero_point;
          acc = std::max(acc, params.activation_min);
          acc = std::min(acc, params.activation_max);
          output_data[Offset4D(params.output_height, params.output_width,
                               params.output_depth, batch, out_y, out_x,
                               out_channel)] = static_cast<int8_t>(acc);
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

void* Conv2DInit(TfLiteContext* context, const char*, size_t) {
  TFLITE_DCHECK(context->AllocatePersistentBuffer != nullptr);
  void* buffer =
      context->AllocatePersistentBuffer(context, sizeof(Conv2DKernelData));
  if (buffer != nullptr) {
    std::memset(buffer, 0, sizeof(Conv2DKernelData));
  }
  return buffer;
}

TfLiteStatus Conv2DPrepare(TfLiteContext* context, TfLiteNode* node) {
  MicroContext* micro_context = GetMicroContext(context);
  TF_LITE_ENSURE(context, node->user_data != nullptr);
  TF_LITE_ENSURE(context, node->builtin_data != nullptr);
  auto* data = static_cast<Conv2DKernelData*>(node->user_data);
  const auto* conv_params =
      static_cast<const TfLiteConvParams*>(node->builtin_data);

  TfLiteTensor* input =
      micro_context->AllocateTempInputTensor(node, kConvInputTensor);
  TF_LITE_ENSURE(context, input != nullptr);
  TfLiteTensor* filter =
      micro_context->AllocateTempInputTensor(node, kConvWeightsTensor);
  TF_LITE_ENSURE(context, filter != nullptr);
  TfLiteTensor* bias =
      micro_context->AllocateTempInputTensor(node, kConvBiasTensor);
  TfLiteTensor* output =
      micro_context->AllocateTempOutputTensor(node, kConvOutputTensor);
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
  TF_LITE_ENSURE(context, conv_params->padding == kTfLitePaddingValid ||
                              conv_params->padding == kTfLitePaddingSame);

  data->params.input_zero_point = input->params.zero_point;
  data->params.filter_zero_point = filter->params.zero_point;
  data->params.output_zero_point = output->params.zero_point;
  data->params.output_right_shift = 0;
  TF_LITE_ENSURE(context,
                 PopulateInt8ActivationRange(conv_params->activation, output,
                                             &data->params.activation_min,
                                             &data->params.activation_max));
  data->params.batches = input->dims->data[0];
  data->params.input_height = input->dims->data[1];
  data->params.input_width = input->dims->data[2];
  data->params.input_depth = input->dims->data[3];
  data->params.output_depth = filter->dims->data[0];
  data->params.filter_height = filter->dims->data[1];
  data->params.filter_width = filter->dims->data[2];
  TF_LITE_ENSURE_EQ(context, filter->dims->data[3], data->params.input_depth);
  data->params.output_height = output->dims->data[1];
  data->params.output_width = output->dims->data[2];
  TF_LITE_ENSURE_EQ(context, output->dims->data[0], data->params.batches);
  TF_LITE_ENSURE_EQ(context, output->dims->data[3], data->params.output_depth);
  data->params.stride_height = conv_params->stride_height;
  data->params.stride_width = conv_params->stride_width;
  data->params.dilation_height = conv_params->dilation_height_factor;
  data->params.dilation_width = conv_params->dilation_width_factor;
  TF_LITE_ENSURE(context,
                 HasSymmetricPadding(
                     conv_params->padding, data->params.input_height,
                     data->params.output_height, data->params.filter_height,
                     data->params.stride_height, data->params.dilation_height));
  TF_LITE_ENSURE(context,
                 HasSymmetricPadding(
                     conv_params->padding, data->params.input_width,
                     data->params.output_width, data->params.filter_width,
                     data->params.stride_width, data->params.dilation_width));
  data->params.pad_height = ComputePaddingBefore(
      conv_params->padding, data->params.input_height,
      data->params.output_height, data->params.filter_height,
      data->params.stride_height, data->params.dilation_height);
  data->params.pad_width = ComputePaddingBefore(
      conv_params->padding, data->params.input_width, data->params.output_width,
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
      data->has_bias && IsConv2DInt8RequantizedSupportedByLuna(data->params) &&
      FilterZeroPointsAreZero(filter, data->params.output_depth);
  data->prepared_filters = nullptr;
  data->prepared_filter_count = 0;
  data->use_prepared_filters = false;
  if (data->can_use_luna) {
    FindTileShape(data);
  }
  data->can_use_luna = data->tile_output_depth > 0;
  if (data->can_use_luna) {
    TryPrepareFilterTiles(context, data, filter->data.int8);
  }
  if (data->can_use_luna) {
    const Conv2DInt8Params tile_params =
        TileParams(*data, data->tile_output_depth, data->tile_output_height);
    data->tile_input_bytes = ConvInputBytes(tile_params);
    data->tile_filter_bytes =
        data->use_prepared_filters
            ? Conv2DInt8PackedFilterBytes(tile_params)
            : ConvFilterBytes(data->params, data->tile_output_depth);
    data->tile_bias_bytes = ConvBiasBytes(*data, data->tile_output_depth);
    data->scratch_bytes =
        data->use_prepared_filters
            ? Conv2DInt8RequantizedPreparedScratchBytes(tile_params)
            : Conv2DInt8RequantizedScratchBytes(tile_params);
  } else {
    data->tile_input_bytes = 0;
    data->tile_filter_bytes = 0;
    data->tile_bias_bytes = 0;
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

TfLiteStatus Conv2DEval(TfLiteContext* context, TfLiteNode* node) {
  const auto* data = static_cast<const Conv2DKernelData*>(node->user_data);
  TF_LITE_ENSURE(context, data != nullptr);

  const TfLiteEvalTensor* input =
      tflite::micro::GetEvalInput(context, node, kConvInputTensor);
  const TfLiteEvalTensor* filter =
      tflite::micro::GetEvalInput(context, node, kConvWeightsTensor);
  const TfLiteEvalTensor* bias =
      tflite::micro::GetEvalInput(context, node, kConvBiasTensor);
  TfLiteEvalTensor* output =
      tflite::micro::GetEvalOutput(context, node, kConvOutputTensor);
  TF_LITE_ENSURE(context, input != nullptr);
  TF_LITE_ENSURE(context, filter != nullptr);
  TF_LITE_ENSURE(context, output != nullptr);

  const int8_t* input_data = tflite::micro::GetTensorData<int8_t>(input);
  const int8_t* filter_data = tflite::micro::GetTensorData<int8_t>(filter);
  const int32_t* bias_data =
      tflite::micro::GetOptionalTensorData<int32_t>(bias);
  int8_t* output_data = tflite::micro::GetTensorData<int8_t>(output);
  Conv2DInt8Params effective_params = data->params;
  const int source_output_tensor_index = node->outputs->data[kConvOutputTensor];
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
    uintptr_t scratch_address = 0;
    const bool shared_ok =
        AssignSharedRegion(data->tile_input_bytes, &shared_offset,
                           &input_address) &&
        AssignSharedRegion(data->tile_filter_bytes, &shared_offset,
                           &filter_address) &&
        AssignSharedRegion(data->tile_bias_bytes, &shared_offset,
                           &bias_address) &&
        AssignSharedRegion(data->scratch_bytes, &shared_offset,
                           &scratch_address);
    TF_LITE_ENSURE(context, shared_ok);

    auto* shared_input = reinterpret_cast<int8_t*>(input_address);
    auto* shared_filter = reinterpret_cast<int8_t*>(filter_address);
    auto* shared_bias = reinterpret_cast<int32_t*>(bias_address);
    auto* shared_scratch = reinterpret_cast<int8_t*>(scratch_address);

    uint64_t phase_start = 0;
    const int filter_depth_stride = effective_params.input_depth *
                                    effective_params.filter_height *
                                    effective_params.filter_width;
    int filter_index = 0;
    for (int tile_start = 0; tile_start < effective_params.output_depth;
         tile_start += data->tile_output_depth, ++filter_index) {
      const int current_output_depth = std::min(
          data->tile_output_depth, effective_params.output_depth - tile_start);
      const int filter_tile_bytes =
          ConvFilterBytes(effective_params, current_output_depth);
      const int bias_tile_bytes = ConvBiasBytes(*data, current_output_depth);
      const Conv2DInt8PreparedFilter* prepared_filter =
          data->use_prepared_filters &&
                  filter_index < data->prepared_filter_count
              ? &data->prepared_filters[filter_index]
              : nullptr;

      phase_start = LunaReadCycle();
      if (prepared_filter != nullptr && prepared_filter->valid) {
        std::memcpy(shared_filter, prepared_filter->packed_filter,
                    prepared_filter->packed_filter_size);
      } else {
        std::memcpy(shared_filter,
                    filter_data + tile_start * filter_depth_stride,
                    filter_tile_bytes);
      }
      AddLunaKernelProfileSample(&g_luna_breakdown.filter_copy,
                                 LunaReadCycle() - phase_start);

      phase_start = LunaReadCycle();
      std::memcpy(shared_bias, bias_data + tile_start, bias_tile_bytes);
      if (prepared_filter != nullptr && prepared_filter->valid &&
          effective_params.input_zero_point != 0) {
        for (int channel = 0; channel < current_output_depth; ++channel) {
          shared_bias[channel] -= effective_params.input_zero_point *
                                  prepared_filter->filter_sums[channel];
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
        Conv2DInt8Params spatial_tile_params =
            TileParams(*data, current_output_depth, current_output_height);
        spatial_tile_params.activation_max = effective_params.activation_max;
        if (prepared_filter != nullptr && prepared_filter->valid) {
          spatial_tile_params.input_zero_point = 0;
        }

        phase_start = LunaReadCycle();
        CopyInputTileToChw(data->params, input_data,
                           output_y_start * data->params.stride_height -
                               data->params.pad_height,
                           current_input_height, shared_scratch,
                           data->scratch_bytes, shared_input);
        AddLunaKernelProfileSample(&g_luna_breakdown.input_copy,
                                   LunaReadCycle() - phase_start);

        phase_start = LunaReadCycle();
        int8_t* tile_output =
            output_data + Offset4D(effective_params.output_height,
                                   effective_params.output_width,
                                   effective_params.output_depth, 0,
                                   output_y_start, 0, tile_start);
        const Conv2DInt8Status status =
            prepared_filter != nullptr && prepared_filter->valid
                ? Conv2DInt8RequantizedPreparedFilterChwInput(
                      spatial_tile_params, shared_input, shared_filter,
                      prepared_filter->packed_filter_size, prepared_filter,
                      shared_bias, data->output_multiplier + tile_start,
                      data->output_shift + tile_start, tile_output,
                      effective_params.output_depth, shared_scratch,
                      data->scratch_bytes)
                : Conv2DInt8RequantizedCachedFilterChwInput(
                      spatial_tile_params, shared_input, shared_filter,
                      shared_bias, data->output_multiplier + tile_start,
                      data->output_shift + tile_start, tile_output,
                      effective_params.output_depth, shared_scratch,
                      data->scratch_bytes,
                      filter_data + tile_start * filter_depth_stride);
        AddLunaKernelProfileSample(&g_luna_breakdown.luna_call,
                                   LunaReadCycle() - phase_start);
        if (status != kConv2DInt8Ok) {
          MicroPrintf("LUNA conv2d_int8 failed: %d", static_cast<int>(status));
          return kTfLiteError;
        }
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
  Conv2DReferencePerChannel(*data, input_data, filter_data, bias_data,
                            output_data);
  AddLunaKernelProfileSample(&g_fallback_profile,
                             LunaReadCycle() - profile_start);
  return kTfLiteOk;
}

}  // namespace

TFLMRegistration Register_CONV_2D_INT8() {
  return tflite::micro::RegisterOp(Conv2DInit, Conv2DPrepare, Conv2DEval);
}

void ResetConv2DInt8KernelStats() {
  ResetLunaKernelProfileStats(&g_luna_profile);
  ResetLunaKernelProfileStats(&g_fallback_profile);
  ResetLunaKernelProfileBreakdown(&g_luna_breakdown);
  ResetConv2DInt8InternalProfile();
}

int Conv2DInt8LunaEvalCount() { return g_luna_profile.eval_count; }

int Conv2DInt8FallbackEvalCount() { return g_fallback_profile.eval_count; }

LunaKernelProfileStats Conv2DInt8LunaProfile() { return g_luna_profile; }

LunaKernelProfileStats Conv2DInt8FallbackProfile() {
  return g_fallback_profile;
}

LunaKernelProfileBreakdown Conv2DInt8LunaBreakdown() {
  return g_luna_breakdown;
}

}  // namespace luna
}  // namespace tflite
