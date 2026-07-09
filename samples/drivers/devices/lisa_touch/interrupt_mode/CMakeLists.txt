cmake_minimum_required(VERSION 3.19)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(BOARD STREQUAL "venusa_rd_evb")
    list(FIND CONFIG_FILES overlay_venusa.conf _venusa_config_index)
    if(_venusa_config_index EQUAL -1)
        list(APPEND CONFIG_FILES overlay_venusa.conf)
    endif()
    message(STATUS "---venusa_rd_evb append overlay_venusa.conf---")
endif()

find_package(listenai-cmake REQUIRED HINTS $ENV{ARCS_BASE})

project(arcs)

listenai_add_executable(${PROJECT_NAME})

target_sources(${PROJECT_NAME} PRIVATE src/main.c)

