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
#ifndef TENSORFLOW_LITE_MICRO_KERNELS_LUNA_POOLING_INT8_H_
#define TENSORFLOW_LITE_MICRO_KERNELS_LUNA_POOLING_INT8_H_

#include <cstdint>

#include "tensorflow/lite/micro/kernels/luna/profiling.h"

namespace tflite {
namespace luna {

enum PoolingInt8Type {
  kPoolingInt8Max = 0,
  kPoolingInt8Average = 1,
};

struct PoolingInt8Params {
  int32_t input_zero_point;
  int32_t output_zero_point;
  int32_t output_right_shift;
  int32_t activation_min;
  int32_t activation_max;

  int batches;
  int input_height;
  int input_width;
  int depth;
  int filter_height;
  int filter_width;
  int output_height;
  int output_width;
  int stride_height;
  int stride_width;
  int pad_height;
  int pad_width;
  PoolingInt8Type type;
};

enum PoolingInt8Status {
  kPoolingInt8Ok = 0,
  kPoolingInt8Fallback = 1,
  kPoolingInt8InvalidArgument = -1,
  kPoolingInt8LunaError = -2,
};

bool IsPoolingInt8SupportedByLuna(const PoolingInt8Params& params);

int PoolingInt8ScratchBytes(const PoolingInt8Params& params);

void PoolingInt8Reference(const PoolingInt8Params& params,
                          const int8_t* input_data, int8_t* output_data);

PoolingInt8Status PoolingInt8(const PoolingInt8Params& params,
                              const int8_t* input_data, int8_t* output_data,
                              int8_t* scratch_data, int scratch_size);

void ResetPoolingInt8InternalProfile();
LunaKernelInternalProfile MaxPoolingInt8InternalProfile();
LunaKernelInternalProfile AveragePoolingInt8InternalProfile();

}  // namespace luna
}  // namespace tflite

#endif  // TENSORFLOW_LITE_MICRO_KERNELS_LUNA_POOLING_INT8_H_
