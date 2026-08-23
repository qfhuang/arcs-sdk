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
#ifndef TENSORFLOW_LITE_MICRO_KERNELS_LUNA_POOLING_H_
#define TENSORFLOW_LITE_MICRO_KERNELS_LUNA_POOLING_H_

#include "tensorflow/lite/micro/micro_common.h"
#include "tensorflow/lite/micro/kernels/luna/profiling.h"

namespace tflite {
namespace luna {

TFLMRegistration Register_MAX_POOL_2D_INT8();
TFLMRegistration Register_AVERAGE_POOL_2D_INT8();

void ResetPoolingInt8KernelStats();
int MaxPool2DInt8LunaEvalCount();
int AveragePool2DInt8LunaEvalCount();
int PoolingInt8FallbackEvalCount();
LunaKernelProfileStats MaxPool2DInt8LunaProfile();
LunaKernelProfileStats AveragePool2DInt8LunaProfile();
LunaKernelProfileStats PoolingInt8FallbackProfile();
LunaKernelProfileBreakdown MaxPool2DInt8LunaBreakdown();
LunaKernelProfileBreakdown AveragePool2DInt8LunaBreakdown();

}  // namespace luna
}  // namespace tflite

#endif  // TENSORFLOW_LITE_MICRO_KERNELS_LUNA_POOLING_H_
