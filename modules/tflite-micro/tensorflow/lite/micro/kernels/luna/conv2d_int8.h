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
#ifndef TENSORFLOW_LITE_MICRO_KERNELS_LUNA_CONV2D_INT8_H_
#define TENSORFLOW_LITE_MICRO_KERNELS_LUNA_CONV2D_INT8_H_

#include <cstdint>

#include "tensorflow/lite/micro/kernels/luna/profiling.h"

namespace tflite {
namespace luna {

struct Conv2DInt8Params {
  int32_t input_zero_point;
  int32_t filter_zero_point;
  int32_t output_zero_point;
  int32_t output_right_shift;
  int32_t activation_min;
  int32_t activation_max;

  int batches;
  int input_height;
  int input_width;
  int input_depth;
  int filter_height;
  int filter_width;
  int output_depth;
  int output_height;
  int output_width;
  int stride_height;
  int stride_width;
  int dilation_height;
  int dilation_width;
  int pad_height;
  int pad_width;
};

enum Conv2DInt8Status {
  kConv2DInt8Ok = 0,
  kConv2DInt8Fallback = 1,
  kConv2DInt8InvalidArgument = -1,
  kConv2DInt8LunaError = -2,
};

bool IsConv2DInt8SupportedByLuna(const Conv2DInt8Params& params);

bool IsConv2DInt8RequantizedSupportedByLuna(const Conv2DInt8Params& params);

int Conv2DInt8ScratchBytes(const Conv2DInt8Params& params);

int Conv2DInt8RequantizedScratchBytes(const Conv2DInt8Params& params);

struct Conv2DInt8PreparedFilter {
  bool valid;
  Conv2DInt8Params params;
  const int8_t* packed_filter;
  const int32_t* filter_sums;
  int packed_filter_size;
  int filter_sums_count;
};

int Conv2DInt8PackedFilterBytes(const Conv2DInt8Params& params);

int Conv2DInt8FilterSumsBytes(const Conv2DInt8Params& params);

int Conv2DInt8RequantizedPreparedScratchBytes(const Conv2DInt8Params& params);

void Conv2DInt8Reference(const Conv2DInt8Params& params,
                         const int8_t* input_data, const int8_t* filter_data,
                         const int32_t* bias_data, int8_t* output_data);

Conv2DInt8Status Conv2DInt8(const Conv2DInt8Params& params,
                            const int8_t* input_data, const int8_t* filter_data,
                            const int32_t* bias_data, int8_t* output_data,
                            int8_t* scratch_data, int scratch_size);

Conv2DInt8Status Conv2DInt8Requantized(
    const Conv2DInt8Params& params, const int8_t* input_data,
    const int8_t* filter_data, const int32_t* bias_data,
    const int32_t* output_multiplier, const int* output_shift,
    int8_t* output_data, int8_t* scratch_data, int scratch_size);

Conv2DInt8Status Conv2DInt8RequantizedCachedFilter(
    const Conv2DInt8Params& params, const int8_t* input_data,
    const int8_t* filter_data, const int32_t* bias_data,
    const int32_t* output_multiplier, const int* output_shift,
    int8_t* output_data, int output_depth_stride, int8_t* scratch_data,
    int scratch_size, const void* filter_cache_key);

Conv2DInt8Status Conv2DInt8RequantizedCachedFilterChwInput(
    const Conv2DInt8Params& params, const int8_t* input_chw_data,
    const int8_t* filter_data, const int32_t* bias_data,
    const int32_t* output_multiplier, const int* output_shift,
    int8_t* output_data, int output_depth_stride, int8_t* scratch_data,
    int scratch_size, const void* filter_cache_key);

Conv2DInt8Status Conv2DInt8PrepareFilter(
    const Conv2DInt8Params& params, const int8_t* filter_data, bool has_bias,
    Conv2DInt8PreparedFilter* prepared_filter, int8_t* packed_filter_buffer,
    int packed_filter_buffer_size, int32_t* filter_sums_buffer,
    int filter_sums_count);

Conv2DInt8Status Conv2DInt8RequantizedPreparedFilter(
    const Conv2DInt8Params& params, const int8_t* input_data,
    const int8_t* packed_filter_data, int packed_filter_size,
    const Conv2DInt8PreparedFilter* prepared_filter, const int32_t* bias_data,
    const int32_t* output_multiplier, const int* output_shift,
    int8_t* output_data, int output_depth_stride, int8_t* scratch_data,
    int scratch_size);

Conv2DInt8Status Conv2DInt8RequantizedPreparedFilterChwInput(
    const Conv2DInt8Params& params, const int8_t* input_chw_data,
    const int8_t* packed_filter_data, int packed_filter_size,
    const Conv2DInt8PreparedFilter* prepared_filter, const int32_t* bias_data,
    const int32_t* output_multiplier, const int* output_shift,
    int8_t* output_data, int output_depth_stride, int8_t* scratch_data,
    int scratch_size);

void ResetConv2DInt8InternalProfile();
LunaKernelInternalProfile Conv2DInt8InternalProfile();

}  // namespace luna
}  // namespace tflite

#endif  // TENSORFLOW_LITE_MICRO_KERNELS_LUNA_CONV2D_INT8_H_
