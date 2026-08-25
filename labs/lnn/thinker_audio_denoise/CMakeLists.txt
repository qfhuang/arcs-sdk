cmake_minimum_required(VERSION 3.19)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

find_package(listenai-cmake REQUIRED HINTS $ENV{ARCS_BASE})

project(lnn_thinker_audio_denoise C)

set(CONFIG_ALGO_DMA_COPY_USE_DMA 1)
set(CONFIG_ALGO_DMA_CHANNEL_PERSISTENT 1)

add_subdirectory(
    ${CMAKE_CURRENT_LIST_DIR}/../common/arcs
    ${CMAKE_CURRENT_BINARY_DIR}/lnn_common_arcs
)

listenai_add_executable(${PROJECT_NAME})

target_sources(${PROJECT_NAME} PRIVATE
    src/main.c
    src/denoise_model.c
    src/dsp/denoise.c
    src/dsp/kiss_fft.c
    src/dsp/pitch.c
    src/dsp/celt_lpc.c
)

target_include_directories(${PROJECT_NAME} PRIVATE
    src
    src/dsp
)

# The imported RNNoise/Opus DSP explicitly rejects fast-math because NaN and
# extreme input handling is part of its safety contract.
target_compile_options(${PROJECT_NAME} PRIVATE -fno-fast-math)

listenai_add_linker_section(
    FILE ${CMAKE_CURRENT_SOURCE_DIR}/linker/thinker-apram.ld
    SLOT COMPONENTS
    SORT_KEY "50-app"
)

target_link_libraries(${PROJECT_NAME} PRIVATE
    thinker
    arcs_dma_cpy
    m
)

set(DENOISE_MODEL_RESOURCE denoise_arcs.bin)

if(NOT EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/resources/${DENOISE_MODEL_RESOURCE})
    message(FATAL_ERROR "Audio denoise model not found: resources/${DENOISE_MODEL_RESOURCE}")
endif()

configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/resources/${DENOISE_MODEL_RESOURCE}
    ${CMAKE_CURRENT_BINARY_DIR}/${DENOISE_MODEL_RESOURCE}
    COPYONLY
)

file(SIZE ${CMAKE_CURRENT_SOURCE_DIR}/resources/${DENOISE_MODEL_RESOURCE} DENOISE_MODEL_SIZE)
math(EXPR DENOISE_MODEL_EXPECTED "${CONFIG_THINKER_AUDIO_DENOISE_MODEL_SIZE}")

if(NOT DENOISE_MODEL_SIZE EQUAL DENOISE_MODEL_EXPECTED)
    message(FATAL_ERROR
        "audio denoise model size mismatch: resource=${DENOISE_MODEL_SIZE}, "
        "Kconfig=${DENOISE_MODEL_EXPECTED}"
    )
endif()
