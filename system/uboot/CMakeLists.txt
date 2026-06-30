cmake_minimum_required(VERSION 3.19)

if(NOT DEFINED ARCS_SDK_BASE)
    set(ARCS_SDK_BASE "$ENV{ARCS_BASE}")
endif()

if(NOT ARCS_SDK_BASE)
    get_filename_component(ARCS_SDK_BASE "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
endif()

if(NOT DEFINED CHIP)
    # BOARD -> CHIP 分发：venusa_* 走 venusa-chip.cmake，其他默认 arcs。
    if(DEFINED BOARD AND BOARD MATCHES "^venusa")
        set(CHIP venusa)
    else()
        set(CHIP arcs)
    endif()
endif()

if(NOT DEFINED ARCH)
    set(ARCH riscv)
endif()

# Load the cross toolchain before the first project() call. Otherwise CMake can
# initialize this standalone boot build as a host project (Darwin/arm64 on macOS)
# and later pass host-only flags such as -arch to the RISC-V compiler.
include(${ARCS_SDK_BASE}/cmake/${ARCH}-toolchain.cmake)

project(boot NONE)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
include(${CMAKE_CURRENT_LIST_DIR}/cmake/boot_standalone.cmake)
