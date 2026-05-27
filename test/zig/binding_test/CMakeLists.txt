cmake_minimum_required(VERSION 3.19)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

find_package(listenai-cmake REQUIRED HINTS $ENV{ARCS_BASE})

project(zig_binding_test)

set(LISTENAI_ZIG_APP ${CMAKE_CURRENT_SOURCE_DIR}/src/zig_app.zig)

listenai_add_executable(${PROJECT_NAME})
listenai_maybe_enable_zig_target(${PROJECT_NAME})

target_sources(${PROJECT_NAME} PRIVATE src/main.c)

# 添加驱动头文件路径 (用于 struct sizeof 验证)
target_include_directories(${PROJECT_NAME} PRIVATE
    $ENV{ARCS_BASE}/drivers/lisa_device
    $ENV{ARCS_BASE}/drivers/lisa_gpio
    $ENV{ARCS_BASE}/drivers/lisa_uart
    $ENV{ARCS_BASE}/drivers/lisa_i2c
    $ENV{ARCS_BASE}/drivers/lisa_spi
    $ENV{ARCS_BASE}/drivers/lisa_adc
    $ENV{ARCS_BASE}/drivers/lisa_pwm
    $ENV{ARCS_BASE}/drivers/lisa_flash
    $ENV{ARCS_BASE}/drivers/lisa_display
    $ENV{ARCS_BASE}/drivers/lisa_audio
    $ENV{ARCS_BASE}/drivers/lisa_rtc
)
