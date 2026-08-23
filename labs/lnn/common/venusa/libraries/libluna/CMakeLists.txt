# Copyright (c) 2026, LISTENAI
# SPDX-License-Identifier: Apache-2.0

set(LUNA_LIB_PATH "${CMAKE_CURRENT_SOURCE_DIR}/lib/libluna.a")

add_library(lunna INTERFACE)

target_include_directories(lunna INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(lunna INTERFACE
    "${LUNA_LIB_PATH}"
)
