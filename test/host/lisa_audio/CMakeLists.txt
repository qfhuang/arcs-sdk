cmake_minimum_required(VERSION 3.16)
project(lisa_audio_host_test C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

set(REPO_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../..)
set(UNITY_ROOT ${REPO_ROOT}/modules/unity/src)
set(AUDIO_ROOT ${REPO_ROOT}/drivers/lisa_audio)

add_executable(tests
    ${UNITY_ROOT}/unity.c
    ${AUDIO_ROOT}/port/arcs/lisa_audio_diag_core.c
    test_lisa_audio.c
    test_audio_buffer_owner.c
    test_audio_ownership_diag.c
    test_audio_pool_runtime.c
    test_play_pool_recovery.c
    test_audio_diag_core.c
    test_audio_pairing.c
)

target_include_directories(tests PRIVATE
    ${UNITY_ROOT}
    ${AUDIO_ROOT}
    ${AUDIO_ROOT}/port/arcs
)

target_compile_options(tests PRIVATE -Wall -Wextra -Werror)

enable_testing()
add_test(NAME lisa_audio_host_tests COMMAND tests)

add_test(
    NAME lisa_audio_tx_callback_wiring
    COMMAND ${CMAKE_COMMAND}
        -DDRIVER_SOURCE=${AUDIO_ROOT}/port/arcs/lisa_audio_play.c
        -P ${CMAKE_CURRENT_SOURCE_DIR}/verify_tx_callback_wiring.cmake
)

add_test(
    NAME lisa_audio_play_recovery_wiring
    COMMAND ${CMAKE_COMMAND}
        -DDRIVER_SOURCE=${AUDIO_ROOT}/port/arcs/lisa_audio_play.c
        -DRECORD_SOURCE=${AUDIO_ROOT}/port/arcs/lisa_audio_record.c
        -DINTERNAL_HEADER=${AUDIO_ROOT}/port/arcs/lisa_audio_internal.h
        -DDISPATCH_SOURCE=${AUDIO_ROOT}/lisa_audio_arcs.c
        -P ${CMAKE_CURRENT_SOURCE_DIR}/verify_play_recovery_wiring.cmake
)

foreach(variant IN ITEMS
        hardware_echo
        soft_echo
        echo_disabled
        record_non_pipo
        diagnostics
        flight_recorder
        timestamp_sync_default
        timestamp_sync_disabled)
    add_test(
        NAME lisa_audio_variant_${variant}
        COMMAND ${CMAKE_COMMAND}
            -DSDK_ROOT=${REPO_ROOT}
            -DVARIANT=${variant}
            -DBUILD_ROOT=${CMAKE_CURRENT_BINARY_DIR}
            -DBUILD_DIR=${CMAKE_CURRENT_BINARY_DIR}/sdk_variant_${variant}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/run_sdk_variant.cmake
    )
endforeach()
