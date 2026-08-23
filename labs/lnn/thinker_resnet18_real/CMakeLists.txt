cmake_minimum_required(VERSION 3.19)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

find_package(listenai-cmake REQUIRED HINTS $ENV{ARCS_BASE})

set(THINKER_RESNET18_REAL_CP_TARGET thinker_resnet18_real_cp)
set(THINKER_RESNET18_REAL_AP_TARGET thinker_resnet18_real_ap)

project(${THINKER_RESNET18_REAL_CP_TARGET} C)

listenai_add_executable(${PROJECT_NAME})

target_sources(${PROJECT_NAME} PRIVATE
    src/ap_client.c
    src/app.c
    src/board_pins.c
    src/ipc_client.c
    src/ipc_shared.c
    src/main.c
)

target_include_directories(${PROJECT_NAME} PRIVATE
    include
)

function(read_hex_config config_file config_name out_var)
    file(READ ${config_file} config_text)
    string(REGEX MATCH "(^|\n)${config_name}=(0x[0-9A-Fa-f]+)" match "${config_text}")
    if(NOT CMAKE_MATCH_2)
        message(FATAL_ERROR "${config_file} must define ${config_name}=0x...")
    endif()
    set(${out_var} ${CMAKE_MATCH_2} PARENT_SCOPE)
endfunction()

set(FLASH_XIP_BASE 0x30000000)
set(AP_PRJ_CONF ${CMAKE_CURRENT_SOURCE_DIR}/remote/prj.conf)
set(MODEL_BIN ${CMAKE_CURRENT_SOURCE_DIR}/../thinker_resnet18/resources/resnet18_arcs.bin)

read_hex_config(${AP_PRJ_CONF} CONFIG_MEM_FLASH_BASE AP_FLASH_BASE)
read_hex_config(${AP_PRJ_CONF} CONFIG_MEM_FLASH_SIZE AP_FLASH_SIZE)

set(CP_FLASH_BASE ${CONFIG_MEM_FLASH_BASE})
set(CP_FLASH_SIZE ${CONFIG_MEM_FLASH_SIZE})
set(MODEL_FLASH_BASE ${CONFIG_THINKER_RESNET18_REAL_MODEL_ADDR})

if(NOT EXISTS ${MODEL_BIN})
    message(FATAL_ERROR "Model resource not found: ${MODEL_BIN}")
endif()

file(SIZE ${MODEL_BIN} MODEL_BIN_SIZE_BYTES)
math(EXPR MODEL_BIN_SIZE "${MODEL_BIN_SIZE_BYTES}" OUTPUT_FORMAT HEXADECIMAL)

math(EXPR AP_FLASH_OFFSET "${AP_FLASH_BASE} - ${FLASH_XIP_BASE}" OUTPUT_FORMAT HEXADECIMAL)
math(EXPR CP_FLASH_OFFSET "${CP_FLASH_BASE} - ${FLASH_XIP_BASE}" OUTPUT_FORMAT HEXADECIMAL)
math(EXPR MODEL_FLASH_OFFSET "${MODEL_FLASH_BASE} - ${FLASH_XIP_BASE}" OUTPUT_FORMAT HEXADECIMAL)
math(EXPR AP_FLASH_END "${AP_FLASH_BASE} + ${AP_FLASH_SIZE}" OUTPUT_FORMAT HEXADECIMAL)
math(EXPR CP_FLASH_END "${CP_FLASH_BASE} + ${CP_FLASH_SIZE}" OUTPUT_FORMAT HEXADECIMAL)

if(NOT AP_FLASH_BASE EQUAL FLASH_XIP_BASE)
    message(FATAL_ERROR
        "AP image must start at the flash XIP base ${FLASH_XIP_BASE}, got ${AP_FLASH_BASE}"
    )
endif()

if(AP_FLASH_END GREATER CP_FLASH_BASE)
    message(FATAL_ERROR
        "AP flash region overlaps CP: AP end=${AP_FLASH_END}, CP base=${CP_FLASH_BASE}"
    )
endif()

if(CP_FLASH_END GREATER MODEL_FLASH_BASE)
    message(FATAL_ERROR
        "CP flash region overlaps model: CP end=${CP_FLASH_END}, model base=${MODEL_FLASH_BASE}"
    )
endif()

include(ExternalProject)

ExternalProject_Add(
    remote_core
    SOURCE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/remote
    BINARY_DIR ${CMAKE_CURRENT_BINARY_DIR}/remote
    CMAKE_ARGS
        -DCMAKE_BUILD_TYPE=${CMAKE_BUILD_TYPE}
        -DCMAKE_TOOLCHAIN_FILE=${CMAKE_TOOLCHAIN_FILE}
        -DCMAKE_MAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}
        -DBOARD=${BOARD}
        -DCONFIG_THINKER_RESNET18_REAL_CP_FLASH_BASE=${CP_FLASH_BASE}
        -DCONFIG_THINKER_RESNET18_REAL_MODEL_ADDR=${MODEL_FLASH_BASE}
        -DCONFIG_THINKER_RESNET18_REAL_MODEL_SIZE=${MODEL_BIN_SIZE}
        $<$<BOOL:${BOARD_SEARCH_PATH}>:-DBOARD_SEARCH_PATH=${BOARD_SEARCH_PATH}>
    BUILD_ALWAYS 1
    INSTALL_COMMAND ""
)

add_dependencies(${PROJECT_NAME} remote_core)

find_program(PYTHON3 python3 REQUIRED)
set(MERGE_SCRIPT "$ENV{ARCS_BASE}/tools/scripts/merge_bins.py")

add_custom_target(merge_images ALL
    COMMAND ${PYTHON3} ${MERGE_SCRIPT}
            --output ${CMAKE_CURRENT_BINARY_DIR}/merged.bin
            --bin ${AP_FLASH_OFFSET} ${CMAKE_CURRENT_BINARY_DIR}/remote/${THINKER_RESNET18_REAL_AP_TARGET}.bin
            --bin ${CP_FLASH_OFFSET} ${CMAKE_CURRENT_BINARY_DIR}/${PROJECT_NAME}.bin
            --bin ${MODEL_FLASH_OFFSET} ${MODEL_BIN}
    DEPENDS ${PROJECT_NAME} remote_core
    COMMENT "Merging AP image, CP image and ResNet18 model into merged.bin"
)
add_dependencies(merge_images mkhdr)

message(STATUS "========================================")
message(STATUS "Thinker ResNet18 Real Sample")
message(STATUS "========================================")
message(STATUS "AP Core (Thinker):     ${THINKER_RESNET18_REAL_AP_TARGET} @ ${AP_FLASH_BASE} (offset ${AP_FLASH_OFFSET})")
message(STATUS "CP Core (camera/LVGL): ${PROJECT_NAME} @ ${CP_FLASH_BASE} (offset ${CP_FLASH_OFFSET})")
message(STATUS "Model resource:        ${MODEL_BIN} @ ${MODEL_FLASH_BASE} (offset ${MODEL_FLASH_OFFSET}, size ${MODEL_BIN_SIZE})")
message(STATUS "Merged image:          ${CMAKE_CURRENT_BINARY_DIR}/merged.bin")
message(STATUS "========================================")
