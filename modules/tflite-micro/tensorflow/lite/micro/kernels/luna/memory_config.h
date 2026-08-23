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
#ifndef TENSORFLOW_LITE_MICRO_KERNELS_LUNA_MEMORY_CONFIG_H_
#define TENSORFLOW_LITE_MICRO_KERNELS_LUNA_MEMORY_CONFIG_H_

#include <cstddef>
#include <cstdint>

#ifndef TFLM_LUNA_WORKSPACE_BASE
#define TFLM_LUNA_WORKSPACE_BASE 0x20020000u
#endif

#ifndef TFLM_LUNA_WORKSPACE_BYTES
#define TFLM_LUNA_WORKSPACE_BYTES (384u * 1024u)
#endif

namespace tflite {
namespace luna {

inline constexpr uintptr_t kLunaWorkspaceBase = TFLM_LUNA_WORKSPACE_BASE;
inline constexpr size_t kLunaWorkspaceBytes = TFLM_LUNA_WORKSPACE_BYTES;

}  // namespace luna
}  // namespace tflite

#endif  // TENSORFLOW_LITE_MICRO_KERNELS_LUNA_MEMORY_CONFIG_H_
