cmake_minimum_required(VERSION 3.16)
project(lisa_websocket_heartbeat_host_test C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

set(PRJ_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../../components/lisa_websocket)
set(UNITY_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../../modules/unity/src)

add_executable(tests
    ${PRJ_ROOT}/lisa_websocket_heartbeat.c
    ${UNITY_ROOT}/unity.c
    test_lisa_websocket_heartbeat.c
)

target_include_directories(tests PRIVATE
    ${PRJ_ROOT}
    ${UNITY_ROOT}
)

target_compile_options(tests PRIVATE
    -Wall
    -Wextra
    -Werror
)

enable_testing()
add_test(NAME lisa_websocket_heartbeat_host_tests COMMAND tests)
