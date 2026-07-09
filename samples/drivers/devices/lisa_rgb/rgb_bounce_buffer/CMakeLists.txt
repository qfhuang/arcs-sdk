cmake_minimum_required(VERSION 3.19)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(BOARD STREQUAL "venusa_rd_evb")
    list(FIND CONFIG_FILES overlay_venusa.conf _venusa_config_index)
    if(_venusa_config_index EQUAL -1)
        list(APPEND CONFIG_FILES overlay_venusa.conf)
    endif()
endif()

find_package(listenai-cmake REQUIRED HINTS $ENV{ARCS_BASE})

project(lisa_rgb)

listenai_add_executable(${PROJECT_NAME})

target_sources(${PROJECT_NAME} PRIVATE src/main.c)
listenai_target_sources_ifdef(CONFIG_SOC_VENUSA ${PROJECT_NAME} PRIVATE src/st7701s_lcd.c)
