cmake_minimum_required(VERSION 3.19)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(BOARD MATCHES "^arcs")
    set(TFLM_PLATFORM_CONFIG prj_arcs.conf)
elseif(BOARD MATCHES "^venusa")
    set(TFLM_PLATFORM_CONFIG prj_venusa.conf)
else()
    message(FATAL_ERROR "Unsupported TFLM hello_world board: ${BOARD}")
endif()

list(FIND CONFIG_FILES ${TFLM_PLATFORM_CONFIG} TFLM_PLATFORM_CONFIG_INDEX)
if(TFLM_PLATFORM_CONFIG_INDEX EQUAL -1)
    list(APPEND CONFIG_FILES ${TFLM_PLATFORM_CONFIG})
endif()

find_package(listenai-cmake REQUIRED HINTS $ENV{ARCS_BASE})

project(tflite_micro_hello_world C CXX)

add_subdirectory(
    ${CMAKE_CURRENT_LIST_DIR}/../common
    ${CMAKE_CURRENT_BINARY_DIR}/tflite_micro_common
)

set(TFLM_HELLO_WORLD_MODEL
    ${CMAKE_CURRENT_LIST_DIR}/models/hello_world_int8.tflite
)

if(NOT EXISTS ${TFLM_HELLO_WORLD_MODEL})
    message(FATAL_ERROR "TFLM hello_world int8 model not found: ${TFLM_HELLO_WORLD_MODEL}")
endif()

file(READ ${TFLM_HELLO_WORLD_MODEL} TFLM_HELLO_WORLD_MODEL_HEX HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1, "
    TFLM_HELLO_WORLD_MODEL_BYTES "${TFLM_HELLO_WORLD_MODEL_HEX}"
)

set(TFLM_GENERATED_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated)
file(MAKE_DIRECTORY ${TFLM_GENERATED_DIR})
configure_file(
    src/model_data.cc.in
    ${TFLM_GENERATED_DIR}/model_data.cc
    @ONLY
)

listenai_add_executable(${PROJECT_NAME})

target_sources(${PROJECT_NAME} PRIVATE
    src/luna_platform.c
    src/main.cc
    ${TFLM_GENERATED_DIR}/model_data.cc
)

target_include_directories(${PROJECT_NAME} PRIVATE
    src
)

target_link_libraries(${PROJECT_NAME} PRIVATE
    tflite_micro_luna
)
