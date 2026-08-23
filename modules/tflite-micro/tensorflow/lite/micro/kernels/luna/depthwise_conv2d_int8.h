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
#ifndef TENSORFLOW_LITE_MICRO_KERNELS_LUNA_DEPTHWISE_CONV2D_INT8_H_
#define TENSORFLOW_LITE_MICRO_KERNELS_LUNA_DEPTHWISE_CONV2D_INT8_H_

#include <cstdint>

#include "tensorflow/lite/micro/kernels/luna/profiling.h"

namespace tflite {
namespace luna {

struct DepthwiseConv2DInt8Params {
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
  int depth_multiplier;
  int output_height;
  int output_width;
  int output_depth;
  int stride_height;
  int stride_width;
  int dilation_height;
  int dilation_width;
  int pad_height;
  int pad_width;
};

enum DepthwiseConv2DInt8Status {
  kDepthwiseConv2DInt8Ok = 0,
  kDepthwiseConv2DInt8Fallback = 1,
  kDepthwiseConv2DInt8InvalidArgument = -1,
  kDepthwiseConv2DInt8LunaError = -2,
};

bool IsDepthwiseConv2DInt8SupportedByLuna(
    const DepthwiseConv2DInt8Params& params);

bool IsDepthwiseConv2DInt8RequantizedSupportedByLuna(
    const DepthwiseConv2DInt8Params& params);

int DepthwiseConv2DInt8ScratchBytes(const DepthwiseConv2DInt8Params& params);

int DepthwiseConv2DInt8RequantizedScratchBytes(
    const DepthwiseConv2DInt8Params& params);

void DepthwiseConv2DInt8Reference(const DepthwiseConv2DInt8Params& params,
                                  const int8_t* input_data,
                                  const int8_t* filter_data,
                                  const int32_t* bias_data,
                                  int8_t* output_data);

DepthwiseConv2DInt8Status DepthwiseConv2DInt8(
    const DepthwiseConv2DInt8Params& params, const int8_t* input_data,
    const int8_t* filter_data, const int32_t* bias_data, int8_t* output_data,
    int8_t* scratch_data, int scratch_size);

DepthwiseConv2DInt8Status DepthwiseConv2DInt8Requantized(
    const DepthwiseConv2DInt8Params& params, const int8_t* input_data,
    const int8_t* filter_data, const int32_t* bias_data,
    const int32_t* output_multiplier, const int* output_shift,
    int8_t* output_data, int8_t* scratch_data, int scratch_size);

DepthwiseConv2DInt8Status DepthwiseConv2DInt8RequantizedCachedFilter(
    const DepthwiseConv2DInt8Params& params, const int8_t* input_data,
    const int8_t* filter_data, const int32_t* bias_data,
    const int32_t* output_multiplier, const int* output_shift,
    int8_t* output_data, int output_depth_stride, int8_t* scratch_data,
    int scratch_size, const void* filter_cache_key);

void ResetDepthwiseConv2DInt8InternalProfile();
LunaKernelInternalProfile DepthwiseConv2DInt8InternalProfile();

}  // namespace luna
}  // namespace tflite

#endif  // TENSORFLOW_LITE_MICRO_KERNELS_LUNA_DEPTHWISE_CONV2D_INT8_H_
