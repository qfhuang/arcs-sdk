if(NOT DEFINED SDK_ROOT OR NOT DEFINED BUILD_ROOT OR
   NOT DEFINED BUILD_DIR OR NOT DEFINED VARIANT)
    message(FATAL_ERROR
        "SDK_ROOT, BUILD_ROOT, BUILD_DIR, and VARIANT are required")
endif()

get_filename_component(build_root_abs "${BUILD_ROOT}" ABSOLUTE)
get_filename_component(build_dir_abs "${BUILD_DIR}" ABSOLUTE)
file(TO_CMAKE_PATH "${build_root_abs}" build_root_abs)
file(TO_CMAKE_PATH "${build_dir_abs}" build_dir_abs)
string(FIND "${build_dir_abs}/" "${build_root_abs}/" build_prefix_index)
if(NOT build_prefix_index EQUAL 0 OR build_dir_abs STREQUAL build_root_abs)
    message(FATAL_ERROR
        "BUILD_DIR must be a child of BUILD_ROOT before clean build")
endif()
set(BUILD_DIR "${build_dir_abs}")

set(config_args)
set(required_macros)
set(forbidden_macros)

if(VARIANT STREQUAL "hardware_echo")
    list(APPEND config_args -DCONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE=y)
    list(APPEND required_macros CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE)
    list(APPEND forbidden_macros CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
elseif(VARIANT STREQUAL "soft_echo")
    list(APPEND config_args
        -DCONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE=n
        -DCONFIG_LISA_AUDIO_PLAY_SOFT_ECHO=y)
    list(APPEND required_macros CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
    list(APPEND forbidden_macros CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE)
elseif(VARIANT STREQUAL "echo_disabled")
    list(APPEND config_args
        -DCONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE=n
        -DCONFIG_LISA_AUDIO_PLAY_SOFT_ECHO=n
        -DCONFIG_LISA_AUDIO_PLAY_ECHO_NONE=y)
    list(APPEND required_macros CONFIG_LISA_AUDIO_PLAY_ECHO_NONE)
    list(APPEND forbidden_macros
        CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE
        CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
elseif(VARIANT STREQUAL "record_non_pipo")
    list(APPEND config_args -DCONFIG_LISA_AUDIO_RECORD_USE_PIPO=n)
    list(APPEND forbidden_macros CONFIG_LISA_AUDIO_RECORD_USE_PIPO)
elseif(VARIANT STREQUAL "diagnostics")
    list(APPEND config_args -DCONFIG_LISA_AUDIO_DIAGNOSTICS=y)
    list(APPEND required_macros CONFIG_LISA_AUDIO_DIAGNOSTICS)
    list(APPEND forbidden_macros CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
elseif(VARIANT STREQUAL "flight_recorder")
    list(APPEND config_args
        -DCONFIG_LISA_SHELL=y
        -DCONFIG_LISA_AUDIO_DIAGNOSTICS=y
        -DCONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER=y)
    list(APPEND required_macros
        CONFIG_LISA_SHELL
        CONFIG_LISA_AUDIO_DIAGNOSTICS
        CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
elseif(VARIANT STREQUAL "timestamp_sync_default")
    list(APPEND required_macros
        CONFIG_LISA_AUDIO_RECORD_ECHO_TIMESTAMP_SYNC)
elseif(VARIANT STREQUAL "timestamp_sync_disabled")
    list(APPEND config_args
        -DCONFIG_LISA_AUDIO_RECORD_ECHO_TIMESTAMP_SYNC=n)
    list(APPEND forbidden_macros
        CONFIG_LISA_AUDIO_RECORD_ECHO_TIMESTAMP_SYNC)
else()
    message(FATAL_ERROR "Unknown LISA audio variant: ${VARIANT}")
endif()

execute_process(
    COMMAND
        "${SDK_ROOT}/build.sh"
        -C
        -w
        -S "${SDK_ROOT}/test/driver/lisa_audio"
        -B "${BUILD_DIR}"
        -t lisa_audio_device
        -DBOARD=arcs_evb
        ${config_args}
    WORKING_DIRECTORY "${SDK_ROOT}"
    RESULT_VARIABLE build_result
    OUTPUT_VARIABLE build_output
    ERROR_VARIABLE build_error
)

if(NOT build_result EQUAL 0)
    message(FATAL_ERROR
        "LISA audio ${VARIANT} build failed (${build_result})\n"
        "${build_output}\n${build_error}")
endif()

set(autoconf "${BUILD_DIR}/generated/include/autoconf.h")
if(NOT EXISTS "${autoconf}")
    message(FATAL_ERROR "Missing generated config: ${autoconf}")
endif()
file(READ "${autoconf}" config_text)

foreach(macro IN LISTS required_macros)
    string(FIND "${config_text}" "#define ${macro} 1" macro_index)
    if(macro_index EQUAL -1)
        message(FATAL_ERROR
            "${VARIANT} did not enable required macro ${macro}")
    endif()
endforeach()

foreach(macro IN LISTS forbidden_macros)
    string(FIND "${config_text}" "#define ${macro} 1" macro_index)
    if(NOT macro_index EQUAL -1)
        message(FATAL_ERROR
            "${VARIANT} unexpectedly enabled macro ${macro}")
    endif()
endforeach()

message(STATUS "Built and verified real LISA audio driver variant: ${VARIANT}")
