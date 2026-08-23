# Copyright (c) 2026, LISTENAI
# SPDX-License-Identifier: Apache-2.0

if(TARGET tflite_micro_luna)
    return()
endif()

set(TFLM_ROOT "$ENV{ARCS_BASE}/modules/tflite-micro")

if(NOT EXISTS "${TFLM_ROOT}/tensorflow/lite/micro/micro_interpreter.cc")
    message(FATAL_ERROR
        "TensorFlow Lite Micro submodule is not initialized. Run: "
        "git submodule update --init modules/tflite-micro"
    )
endif()

if(CHIP STREQUAL "venusa")
    set(LUNNA_SOURCE_DIR
        "$ENV{ARCS_BASE}/labs/lnn/common/venusa/libraries/libluna"
    )
elseif(CHIP STREQUAL "arcs")
    set(LUNNA_SOURCE_DIR
        "$ENV{ARCS_BASE}/labs/lnn/common/arcs/libraries/lunna"
    )
else()
    message(FATAL_ERROR "Unsupported Luna target chip: ${CHIP}")
endif()

if(NOT TARGET lunna)
    add_subdirectory(
        "${LUNNA_SOURCE_DIR}"
        "${CMAKE_CURRENT_BINARY_DIR}/lunna"
    )
endif()

set(TFLM_CORE_SOURCES
    ${TFLM_ROOT}/tensorflow/lite/micro/debug_log.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/flatbuffer_utils.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/memory_helpers.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/micro_allocation_info.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/micro_allocator.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/micro_context.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/micro_interpreter.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/micro_interpreter_context.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/micro_interpreter_graph.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/micro_log.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/micro_op_resolver.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/micro_profiler.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/micro_resource_variable.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/micro_time.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/micro_utils.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/system_setup.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/arena_allocator/non_persistent_arena_buffer_allocator.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/arena_allocator/persistent_arena_buffer_allocator.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/arena_allocator/single_arena_buffer_allocator.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/memory_planner/greedy_memory_planner.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/memory_planner/linear_memory_planner.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/memory_planner/non_persistent_buffer_planner_shim.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/tflite_bridge/flatbuffer_conversions_bridge.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/tflite_bridge/micro_error_reporter.cc
    ${TFLM_ROOT}/tensorflow/compiler/mlir/lite/schema/schema_utils.cc
    ${TFLM_ROOT}/tensorflow/compiler/mlir/lite/core/api/error_reporter.cc
    ${TFLM_ROOT}/tensorflow/lite/kernels/internal/common.cc
    ${TFLM_ROOT}/tensorflow/lite/kernels/internal/portable_tensor_utils.cc
    ${TFLM_ROOT}/tensorflow/lite/kernels/internal/quantization_util.cc
    ${TFLM_ROOT}/tensorflow/lite/kernels/internal/reference/comparisons.cc
    ${TFLM_ROOT}/tensorflow/lite/kernels/internal/reference/portable_tensor_utils.cc
    ${TFLM_ROOT}/tensorflow/lite/kernels/internal/runtime_shape.cc
    ${TFLM_ROOT}/tensorflow/lite/kernels/internal/tensor_ctypes.cc
    ${TFLM_ROOT}/tensorflow/lite/kernels/internal/tensor_utils.cc
    ${TFLM_ROOT}/tensorflow/lite/kernels/kernel_util.cc
    ${TFLM_ROOT}/tensorflow/lite/core/api/flatbuffer_conversions.cc
    ${TFLM_ROOT}/tensorflow/lite/core/api/tensor_utils.cc
    ${TFLM_ROOT}/tensorflow/lite/core/c/common.cc
)

set(TFLM_LUNA_SOURCES
    ${TFLM_ROOT}/tensorflow/lite/micro/kernels/kernel_util.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/kernels/luna/add.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/kernels/luna/conv2d.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/kernels/luna/conv2d_int8.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/kernels/luna/depthwise_conv2d.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/kernels/luna/depthwise_conv2d_int8.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/kernels/luna/fully_connected.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/kernels/luna/fully_connected_int8.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/kernels/luna/maximum_minimum.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/kernels/luna/pooling.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/kernels/luna/pooling_int8.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/kernels/luna/softmax.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/kernels/maximum_minimum.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/kernels/mul.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/kernels/mul_common.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/kernels/pad.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/kernels/pad_common.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/kernels/quantize.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/kernels/quantize_common.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/kernels/reduce.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/kernels/reduce_common.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/kernels/reshape.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/kernels/reshape_common.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/kernels/sub.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/kernels/sub_common.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/kernels/assign_variable.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/kernels/add.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/kernels/add_common.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/kernels/call_once.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/kernels/concatenation.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/kernels/pack.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/kernels/read_variable.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/kernels/split_v.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/kernels/strided_slice.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/kernels/strided_slice_common.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/kernels/var_handle.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/kernels/logistic.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/kernels/logistic_common.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/kernels/pooling.cc
    ${TFLM_ROOT}/tensorflow/lite/micro/kernels/pooling_common.cc
)

add_library(tflite_micro_luna STATIC
    ${TFLM_CORE_SOURCES}
    ${TFLM_LUNA_SOURCES}
)

target_include_directories(tflite_micro_luna PUBLIC
    ${TFLM_ROOT}
    ${TFLM_ROOT}/third_party/flatbuffers/include
    ${TFLM_ROOT}/third_party/gemmlowp
    ${TFLM_ROOT}/third_party/ruy
    $ENV{ARCS_BASE}/soc/${CHIP}/hal/include/NMSIS/Core/Include
)

target_compile_definitions(tflite_micro_luna PUBLIC
    LUNA_NPU
    TFLM_LUNA_WORKSPACE_BASE=${CONFIG_MEM_APRAM_BASE}
    TFLM_LUNA_WORKSPACE_BYTES=${CONFIG_MEM_APRAM_SIZE}
    TF_LITE_DISABLE_X86_NEON
    TF_LITE_STATIC_MEMORY
    TF_LITE_USE_GLOBAL_CMATH_FUNCTIONS
    TF_LITE_USE_GLOBAL_MAX
    TF_LITE_USE_GLOBAL_MIN
)

target_compile_features(tflite_micro_luna PUBLIC cxx_std_17)

target_compile_options(tflite_micro_luna PRIVATE
    $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions>
    $<$<COMPILE_LANGUAGE:CXX>:-fno-rtti>
    $<$<COMPILE_LANGUAGE:CXX>:-fno-threadsafe-statics>
)

target_link_libraries(tflite_micro_luna PUBLIC
    lunna
    m
)
