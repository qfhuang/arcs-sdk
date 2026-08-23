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
#ifndef TENSORFLOW_LITE_MICRO_KERNELS_LUNA_FULLY_CONNECTED_INT8_H_
#define TENSORFLOW_LITE_MICRO_KERNELS_LUNA_FULLY_CONNECTED_INT8_H_

#include <cstdint>

#include "tensorflow/lite/micro/kernels/luna/profiling.h"

namespace tflite {
namespace luna {

struct FullyConnectedInt8Params {
  int32_t input_zero_point;
  int32_t filter_zero_point;
  int32_t output_zero_point;
  int32_t output_right_shift;
  int32_t activation_min;
  int32_t activation_max;
};

enum FullyConnectedInt8Status {
  kFullyConnectedInt8Ok = 0,
  kFullyConnectedInt8Fallback = 1,
  kFullyConnectedInt8InvalidArgument = -1,
  kFullyConnectedInt8LunaError = -2,
};

bool IsFullyConnectedInt8SupportedByLuna(
    const FullyConnectedInt8Params& params, int batches, int accum_depth,
    int output_depth);

bool IsFullyConnectedInt8RequantizedSupportedByLuna(
    const FullyConnectedInt8Params& params, int batches, int accum_depth,
    int output_depth);

int FullyConnectedInt8RequantizedScratchBytes(int batches, int accum_depth,
                                              int output_depth);

void PackFullyConnectedInt8FilterForLuna(const int8_t* filter_data,
                                         int accum_depth, int output_depth,
                                         int8_t* packed_filter_data);

void FullyConnectedInt8Reference(const FullyConnectedInt8Params& params,
                                 const int8_t* input_data,
                                 const int8_t* filter_data,
                                 const int32_t* bias_data, int batches,
                                 int accum_depth, int output_depth,
                                 int8_t* output_data);

FullyConnectedInt8Status FullyConnectedInt8(
    const FullyConnectedInt8Params& params, const int8_t* input_data,
    const int8_t* filter_data, const int32_t* bias_data, int batches,
    int accum_depth, int output_depth, int8_t* output_data,
    int8_t* filter_scratch, int filter_scratch_size);

FullyConnectedInt8Status FullyConnectedInt8Requantized(
    const FullyConnectedInt8Params& params, const int8_t* input_data,
    const int8_t* filter_data, const int32_t* bias_data,
    const int32_t* output_multiplier, const int* output_shift, int batches,
    int accum_depth, int output_depth, int8_t* output_data,
    int8_t* scratch_data, int scratch_size);

void ResetFullyConnectedInt8InternalProfile();
LunaKernelInternalProfile FullyConnectedInt8InternalProfile();

}  // namespace luna
}  // namespace tflite

#endif  // TENSORFLOW_LITE_MICRO_KERNELS_LUNA_FULLY_CONNECTED_INT8_H_
