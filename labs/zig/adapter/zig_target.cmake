# zig_target.cmake — On-demand Zig build helpers for ARCS SDK targets
#
# This file implements the target-facing part of the centralized Zig flow.
# It is loaded once by `labs/zig/adapter/CMakeLists.txt`.
#
# Target contract:
#   set(LISTENAI_ZIG_APP ${CMAKE_CURRENT_SOURCE_DIR}/src/zig_app.zig)
#   listenai_add_executable(${PROJECT_NAME})
#   listenai_maybe_enable_zig_target(${PROJECT_NAME})
#
# When `LISTENAI_ZIG_APP` is present, the helper will:
#   1. Find the host Zig compiler on demand
#   2. Build the shared `arcs-zig` adapter library
#   3. Compile the target's `.zig` file to a `.o` object
#   4. Link both the adapter and the object into the target
#
# See also: `labs/zig/usage.rst`

function(arcs_zig_ensure_toolchain)
    if(TARGET zig_build)
        return()
    endif()

    get_property(ARCS_ZIG_DIR GLOBAL PROPERTY ARCS_ZIG_ADAPTER_DIR)
    get_property(ARCS_ZIG_SDK_ROOT GLOBAL PROPERTY ARCS_ZIG_SDK_ROOT)

    if(NOT ARCS_ZIG_DIR)
        message(FATAL_ERROR "ARCS Zig adapter is not registered. Ensure labs/zig/adapter is added before enabling Zig target sources.")
    endif()

    find_program(ZIG_COMPILER zig)
    if(NOT ZIG_COMPILER)
        message(FATAL_ERROR "Zig compiler not found. Install from https://ziglang.org/download/")
    endif()

    if(CMAKE_BUILD_TYPE STREQUAL "Debug")
        set(ZIG_OPTIMIZE "Debug")
    elseif(CMAKE_BUILD_TYPE STREQUAL "Release")
        set(ZIG_OPTIMIZE "ReleaseSafe")
    elseif(CMAKE_BUILD_TYPE STREQUAL "MinSizeRel")
        set(ZIG_OPTIMIZE "ReleaseSmall")
    else()
        set(ZIG_OPTIMIZE "ReleaseSafe")
    endif()

    set(ZIG_BUILD_DIR ${CMAKE_BINARY_DIR}/zig-out)
    set(ZIG_CACHE_DIR ${CMAKE_BINARY_DIR}/zig-cache)
    set(ZIG_GLOBAL_CACHE_DIR ${CMAKE_BINARY_DIR}/zig-global-cache)

    add_custom_command(
        OUTPUT ${ZIG_BUILD_DIR}/lib/libarcs-zig.a
        COMMAND ${ZIG_COMPILER} build
            --cache-dir ${ZIG_CACHE_DIR}
            --global-cache-dir ${ZIG_GLOBAL_CACHE_DIR}
            -Doptimize=${ZIG_OPTIMIZE}
            -Dsdk-root=${ARCS_ZIG_SDK_ROOT}
            --prefix ${ZIG_BUILD_DIR}
            --prefix-exe-dir lib
            --prefix-lib-dir lib
        WORKING_DIRECTORY ${ARCS_ZIG_DIR}
        COMMENT "Building ARCS Zig adapter library"
        DEPENDS
            ${ARCS_ZIG_DIR}/src/root.zig
            ${ARCS_ZIG_DIR}/build.zig
    )

    add_custom_target(zig_build
        DEPENDS ${ZIG_BUILD_DIR}/lib/libarcs-zig.a
    )

    add_dependencies(arcs-zig zig_build)
    target_link_directories(arcs-zig INTERFACE ${ZIG_BUILD_DIR}/lib)
    target_link_libraries(arcs-zig INTERFACE ${ZIG_BUILD_DIR}/lib/libarcs-zig.a)
endfunction()

function(zig_add_target_source TARGET ZIG_SOURCE)
    arcs_zig_ensure_toolchain()

    get_property(ARCS_ZIG_DIR GLOBAL PROPERTY ARCS_ZIG_ADAPTER_DIR)
    get_property(ARCS_ZIG_SDK_ROOT GLOBAL PROPERTY ARCS_ZIG_SDK_ROOT)
    set(ARCS_ROOT_ZIG ${ARCS_ZIG_DIR}/src/root.zig)

    get_filename_component(ZIG_BASENAME ${ZIG_SOURCE} NAME_WE)
    set(ZIG_OBJ ${CMAKE_CURRENT_BINARY_DIR}/${ZIG_BASENAME}.o)

    set(SDK_INCLUDE_ARGS "")
    set(SDK_INCLUDE_DIRS
        system/os/inc
        system/log
        system/init
        system/console
        system/ringbuf
        drivers/lisa_device
        drivers/lisa_gpio
        drivers/lisa_uart
        drivers/lisa_i2c
        drivers/lisa_spi
        drivers/lisa_adc
        drivers/lisa_pwm
        drivers/lisa_flash
        drivers/lisa_display
        drivers/lisa_camera
        drivers/lisa_audio
        drivers/lisa_i2s
        drivers/lisa_rtc
        drivers/lisa_sdmmc
        drivers/lisa_touch
        soc/arcs
        soc/common
        modules/wifi_manager/include
        modules/mac_manager/src
        components/lisa_wifi
        soc/arcs/hal/chip/arcs/include/net
        soc/arcs/hal/chip/arcs/include/wifi
    )

    foreach(DIR ${SDK_INCLUDE_DIRS})
        list(APPEND SDK_INCLUDE_ARGS "-I${ARCS_ZIG_SDK_ROOT}/${DIR}")
    endforeach()

    if(CMAKE_BUILD_TYPE STREQUAL "Debug")
        set(ZIG_OPT "Debug")
    elseif(CMAKE_BUILD_TYPE STREQUAL "MinSizeRel")
        set(ZIG_OPT "ReleaseSmall")
    else()
        set(ZIG_OPT "ReleaseSafe")
    endif()

    add_custom_command(
        OUTPUT ${ZIG_OBJ}
        COMMAND ${ZIG_COMPILER} build-obj
            -O${ZIG_OPT}
            -target riscv32-freestanding-none
            -mcpu=baseline_rv32+a+c+m+f-d
            --dep arcs
            -Mroot=${ZIG_SOURCE}
            ${SDK_INCLUDE_ARGS}
            -Marcs=${ARCS_ROOT_ZIG}
            ${SDK_INCLUDE_ARGS}
            -femit-bin=${ZIG_OBJ}
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
        DEPENDS ${ZIG_SOURCE} ${ARCS_ROOT_ZIG} zig_build
        COMMENT "Compiling Zig target source: ${ZIG_BASENAME}.zig"
    )

    add_custom_target(${TARGET}_zig_target DEPENDS ${ZIG_OBJ})
    add_dependencies(${TARGET} ${TARGET}_zig_target)

    target_link_libraries(${TARGET} PRIVATE ${ZIG_OBJ})
endfunction()

function(listenai_maybe_enable_zig_target TARGET)
    if(NOT LISTENAI_ZIG_APP)
        return()
    endif()

    target_link_libraries(${TARGET} PRIVATE arcs-zig)
    zig_add_target_source(${TARGET} ${LISTENAI_ZIG_APP})
endfunction()
