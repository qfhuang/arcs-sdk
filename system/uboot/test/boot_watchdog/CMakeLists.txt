cmake_minimum_required(VERSION 3.16)
project(boot_watchdog_test C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(DEFINED ENV{UNITY_CMAKE_PREFIX})
    list(APPEND CMAKE_PREFIX_PATH "$ENV{UNITY_CMAKE_PREFIX}")
endif()
list(APPEND CMAKE_PREFIX_PATH "/usr/local/lib/cmake")

find_package(unity QUIET)

if(unity_FOUND)
    set(UNITY_LIB unity::framework)
else()
    message(FATAL_ERROR "Not found Unity package")
endif()

set(PRJ_ROOT ../..)
set(BOOT_WATCHDOG_SRC ${PRJ_ROOT}/src/boot_watchdog.c)

add_executable(boot_watchdog_venusa_enabled_tests
    ${BOOT_WATCHDOG_SRC}
    test_boot_watchdog_venusa_enabled.c
)
target_include_directories(boot_watchdog_venusa_enabled_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/fakes
)
target_compile_definitions(boot_watchdog_venusa_enabled_tests PRIVATE
    CONFIG_BOOT_WDT=1
    CONFIG_SOC_VENUSA=1
)
target_link_libraries(boot_watchdog_venusa_enabled_tests PRIVATE ${UNITY_LIB})

add_executable(boot_watchdog_disabled_tests
    ${BOOT_WATCHDOG_SRC}
    test_boot_watchdog_disabled.c
)
target_include_directories(boot_watchdog_disabled_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/fakes
)
target_compile_definitions(boot_watchdog_disabled_tests PRIVATE
    CONFIG_SOC_VENUSA=1
)
target_link_libraries(boot_watchdog_disabled_tests PRIVATE ${UNITY_LIB})

enable_testing()
add_test(NAME boot_watchdog_venusa_enabled_tests COMMAND boot_watchdog_venusa_enabled_tests)
add_test(NAME boot_watchdog_disabled_tests COMMAND boot_watchdog_disabled_tests)
