cmake_minimum_required(VERSION 3.19)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

find_package(listenai-cmake REQUIRED HINTS $ENV{ARCS_BASE})

project(lnn_thinker_translation C)

set(CONFIG_ALGO_DMA_COPY_USE_DMA 1)
set(CONFIG_ALGO_DMA_CHANNEL_PERSISTENT 1)

add_subdirectory(
    ${CMAKE_CURRENT_LIST_DIR}/../common/arcs
    ${CMAKE_CURRENT_BINARY_DIR}/lnn_common_arcs
)

listenai_add_executable(${PROJECT_NAME})

target_sources(${PROJECT_NAME} PRIVATE
    src/main.c
    src/offline_translation.c
    src/translation_vocab.c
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

set(TRANSLATION_RESOURCES
    arcs_encoder.bin
    arcs_decoder.bin
    translation_vocab.bin
)

foreach(resource IN LISTS TRANSLATION_RESOURCES)
    if(NOT EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/resources/${resource})
        message(FATAL_ERROR "Offline translation resource not found: resources/${resource}")
    endif()

    configure_file(
        ${CMAKE_CURRENT_SOURCE_DIR}/resources/${resource}
        ${CMAKE_CURRENT_BINARY_DIR}/${resource}
        COPYONLY
    )
endforeach()

file(SIZE ${CMAKE_CURRENT_SOURCE_DIR}/resources/arcs_encoder.bin TRANSLATION_ENCODER_SIZE)
file(SIZE ${CMAKE_CURRENT_SOURCE_DIR}/resources/arcs_decoder.bin TRANSLATION_DECODER_SIZE)
file(SIZE ${CMAKE_CURRENT_SOURCE_DIR}/resources/translation_vocab.bin TRANSLATION_VOCAB_SIZE)
math(EXPR TRANSLATION_ENCODER_EXPECTED "${CONFIG_THINKER_TRANSLATION_ENCODER_MODEL_SIZE}")
math(EXPR TRANSLATION_DECODER_EXPECTED "${CONFIG_THINKER_TRANSLATION_DECODER_MODEL_SIZE}")
math(EXPR TRANSLATION_VOCAB_EXPECTED "${CONFIG_THINKER_TRANSLATION_VOCAB_SIZE}")

if(NOT TRANSLATION_ENCODER_SIZE EQUAL TRANSLATION_ENCODER_EXPECTED)
    message(FATAL_ERROR
        "arcs_encoder.bin size mismatch: resource=${TRANSLATION_ENCODER_SIZE}, "
        "Kconfig=${TRANSLATION_ENCODER_EXPECTED}"
    )
endif()
if(NOT TRANSLATION_DECODER_SIZE EQUAL TRANSLATION_DECODER_EXPECTED)
    message(FATAL_ERROR
        "arcs_decoder.bin size mismatch: resource=${TRANSLATION_DECODER_SIZE}, "
        "Kconfig=${TRANSLATION_DECODER_EXPECTED}"
    )
endif()
if(NOT TRANSLATION_VOCAB_SIZE EQUAL TRANSLATION_VOCAB_EXPECTED)
    message(FATAL_ERROR
        "translation_vocab.bin size mismatch: resource=${TRANSLATION_VOCAB_SIZE}, "
        "Kconfig=${TRANSLATION_VOCAB_EXPECTED}"
    )
endif()
