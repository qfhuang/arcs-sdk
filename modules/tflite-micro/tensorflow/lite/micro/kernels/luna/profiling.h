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
#ifndef TENSORFLOW_LITE_MICRO_KERNELS_LUNA_PROFILING_H_
#define TENSORFLOW_LITE_MICRO_KERNELS_LUNA_PROFILING_H_

#include <cstdint>

#if defined(__riscv)
#include "core_feature_base.h"
#endif

namespace tflite {
namespace luna {

struct LunaKernelProfileStats {
  int eval_count;
  uint64_t total_cycles;
  uint64_t min_cycles;
  uint64_t max_cycles;
};

struct LunaKernelProfileBreakdown {
  LunaKernelProfileStats input_copy;
  LunaKernelProfileStats filter_copy;
  LunaKernelProfileStats bias_copy;
  LunaKernelProfileStats luna_call;
  LunaKernelProfileStats output_copy;
};

struct LunaKernelInternalProfile {
  LunaKernelProfileStats input_transform;
  LunaKernelProfileStats filter_transform;
  LunaKernelProfileStats scratch_clear;
  LunaKernelProfileStats command_config;
  LunaKernelProfileStats weight_pack;
  LunaKernelProfileStats para_pack;
  LunaKernelProfileStats hardware_call;
  LunaKernelProfileStats output_transform;
  LunaKernelProfileStats activation;
};

inline uint64_t LunaReadCycle() {
#if defined(__riscv)
  return __get_rv_cycle();
#else
  return 0;
#endif
}

inline void ResetLunaKernelProfileStats(LunaKernelProfileStats* stats) {
  stats->eval_count = 0;
  stats->total_cycles = 0;
  stats->min_cycles = 0;
  stats->max_cycles = 0;
}

inline void AddLunaKernelProfileSample(LunaKernelProfileStats* stats,
                                       uint64_t cycles) {
  if (stats->eval_count == 0 || cycles < stats->min_cycles) {
    stats->min_cycles = cycles;
  }
  if (stats->eval_count == 0 || cycles > stats->max_cycles) {
    stats->max_cycles = cycles;
  }
  ++stats->eval_count;
  stats->total_cycles += cycles;
}

inline void ResetLunaKernelProfileBreakdown(
    LunaKernelProfileBreakdown* breakdown) {
  ResetLunaKernelProfileStats(&breakdown->input_copy);
  ResetLunaKernelProfileStats(&breakdown->filter_copy);
  ResetLunaKernelProfileStats(&breakdown->bias_copy);
  ResetLunaKernelProfileStats(&breakdown->luna_call);
  ResetLunaKernelProfileStats(&breakdown->output_copy);
}

inline void ResetLunaKernelInternalProfile(
    LunaKernelInternalProfile* profile) {
  ResetLunaKernelProfileStats(&profile->input_transform);
  ResetLunaKernelProfileStats(&profile->filter_transform);
  ResetLunaKernelProfileStats(&profile->scratch_clear);
  ResetLunaKernelProfileStats(&profile->command_config);
  ResetLunaKernelProfileStats(&profile->weight_pack);
  ResetLunaKernelProfileStats(&profile->para_pack);
  ResetLunaKernelProfileStats(&profile->hardware_call);
  ResetLunaKernelProfileStats(&profile->output_transform);
  ResetLunaKernelProfileStats(&profile->activation);
}

}  // namespace luna
}  // namespace tflite

#endif  // TENSORFLOW_LITE_MICRO_KERNELS_LUNA_PROFILING_H_
