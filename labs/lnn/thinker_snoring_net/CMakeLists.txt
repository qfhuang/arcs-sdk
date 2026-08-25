cmake_minimum_required(VERSION 3.19)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

find_package(listenai-cmake REQUIRED HINTS $ENV{ARCS_BASE})

project(lnn_thinker_snoring_net C)

set(CONFIG_ALGO_DMA_COPY_USE_DMA 1)
set(CONFIG_ALGO_DMA_CHANNEL_PERSISTENT 1)

add_subdirectory(
    ${CMAKE_CURRENT_LIST_DIR}/../common/arcs
    ${CMAKE_CURRENT_BINARY_DIR}/lnn_common_arcs
)

listenai_add_executable(${PROJECT_NAME})

target_sources(${PROJECT_NAME} PRIVATE
    src/main.c
    src/snoring_net.c
)

target_include_directories(${PROJECT_NAME} PRIVATE
    src
)

listenai_add_linker_section(
    FILE ${CMAKE_CURRENT_SOURCE_DIR}/linker/thinker-apram.ld
    SLOT COMPONENTS
    SORT_KEY "50-app"
)

target_link_libraries(${PROJECT_NAME} PRIVATE
    thinker
    arcs_dma_cpy
)

set(SNORING_NET_RESOURCES
    snoring_net_64x64_quant_arcs.bin
    input_thinker.bin
)

foreach(resource IN LISTS SNORING_NET_RESOURCES)
    if(NOT EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/resources/${resource})
        message(FATAL_ERROR "Snoring Net resource not found: resources/${resource}")
    endif()

    configure_file(
        ${CMAKE_CURRENT_SOURCE_DIR}/resources/${resource}
        ${CMAKE_CURRENT_BINARY_DIR}/${resource}
        COPYONLY
    )
endforeach()

file(SIZE ${CMAKE_CURRENT_SOURCE_DIR}/resources/snoring_net_64x64_quant_arcs.bin SNORING_NET_MODEL_SIZE)
file(SIZE ${CMAKE_CURRENT_SOURCE_DIR}/resources/input_thinker.bin SNORING_NET_INPUT_SIZE)
math(EXPR SNORING_NET_MODEL_EXPECTED "${CONFIG_THINKER_SNORING_NET_MODEL_SIZE}")
math(EXPR SNORING_NET_INPUT_EXPECTED "${CONFIG_THINKER_SNORING_NET_INPUT_SIZE}")

if(NOT SNORING_NET_MODEL_SIZE EQUAL SNORING_NET_MODEL_EXPECTED)
    message(FATAL_ERROR
        "snoring model size mismatch: resource=${SNORING_NET_MODEL_SIZE}, "
        "Kconfig=${SNORING_NET_MODEL_EXPECTED}"
    )
endif()
if(NOT SNORING_NET_INPUT_SIZE EQUAL SNORING_NET_INPUT_EXPECTED)
    message(FATAL_ERROR
        "snoring input size mismatch: resource=${SNORING_NET_INPUT_SIZE}, "
        "Kconfig=${SNORING_NET_INPUT_EXPECTED}"
    )
endif()
