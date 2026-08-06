cmake_minimum_required(VERSION 3.16)
project(pa_manager_host_tests C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(ARCS_SDK_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../..")
set(UNITY_ROOT "${ARCS_SDK_ROOT}/modules/unity/src")
set(PA_MANAGER_SOURCE
    "${ARCS_SDK_ROOT}/components/app_player/pa_manager.c")

enable_testing()

add_executable(pa_manager_tests
    test_pa_manager.c
    ${PA_MANAGER_SOURCE}
    "${UNITY_ROOT}/unity.c"
)
target_include_directories(pa_manager_tests PRIVATE
    fakes
    "${ARCS_SDK_ROOT}/components/app_player"
    "${UNITY_ROOT}"
)
target_compile_options(pa_manager_tests PRIVATE
    -Wall -Wextra -Werror
)
target_link_libraries(pa_manager_tests PRIVATE pthread)

add_test(NAME pa_manager_tests COMMAND pa_manager_tests)
