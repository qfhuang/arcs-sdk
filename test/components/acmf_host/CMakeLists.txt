cmake_minimum_required(VERSION 3.20)

project(acmf_host_tests C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

enable_testing()
find_package(Threads REQUIRED)

include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/coverage.cmake)

option(ACMF_HOST_RESAMPLE_NON_INTEGER_LPF
    "Enable the non-integer resampler LPF in host tests" ON)

set(ACMF_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../../components/acmf)
set(UNITY_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../../modules/unity/src)

set(ACMF_COMMON_DEFINES
    CONFIG_ACMF_MAX_CARDS=8
    CONFIG_ACMF_MAX_HANDLES=8
    CONFIG_ACMF_MAX_OUTPUTS=4
    CONFIG_ACMF_LOOPBACK_STACK_SIZE=2048
    CONFIG_ACMF_LOOPBACK_BUF_SAMPLES=64
    CONFIG_ACMF_CAPTURE_BUF_SAMPLES=64
    CONFIG_ACMF_CARD_ADC_GAIN_ANALOG_MIC0=30
    CONFIG_ACMF_CARD_ADC_GAIN_DIGITAL_MIC0=1
    CONFIG_ACMF_CARD_ADC_GAIN_ANALOG_MIC1=20
    CONFIG_ACMF_CARD_ADC_GAIN_DIGITAL_MIC1=-2
    CONFIG_LOG=0
)

add_library(acmf_host_fakes STATIC
    ${CMAKE_CURRENT_SOURCE_DIR}/fakes/fake_runtime.c
    ${CMAKE_CURRENT_SOURCE_DIR}/fakes/fake_lisa_os.c
    ${CMAKE_CURRENT_SOURCE_DIR}/support/fake_card.c
)
target_include_directories(acmf_host_fakes BEFORE PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/fakes/include
)
target_include_directories(acmf_host_fakes PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/fakes
    ${CMAKE_CURRENT_SOURCE_DIR}/support
    ${ACMF_ROOT}
    ${UNITY_ROOT}
)
target_compile_definitions(acmf_host_fakes PRIVATE
    _POSIX_C_SOURCE=200809L
    ${ACMF_COMMON_DEFINES}
)
target_link_libraries(acmf_host_fakes PUBLIC Threads::Threads)

function(add_acmf_host_suite target runner)
    add_executable(${target}
        ${runner}
        ${CMAKE_CURRENT_SOURCE_DIR}/support/acmf_test_support.c
        ${UNITY_ROOT}/unity.c
        ${ARGN}
    )

    target_include_directories(${target} BEFORE PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/fakes/include
    )
    target_include_directories(${target} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/support
        ${ACMF_ROOT}
        ${ACMF_ROOT}/card
        ${ACMF_ROOT}/utils
        ${ACMF_ROOT}/utils/tunner
        ${UNITY_ROOT}
    )
    target_compile_definitions(${target} PRIVATE
        _POSIX_C_SOURCE=200809L
        ${ACMF_COMMON_DEFINES}
    )
    if(ACMF_HOST_RESAMPLE_NON_INTEGER_LPF)
        target_compile_definitions(${target} PRIVATE
            CONFIG_ACMF_RESAMPLE_NON_INTEGER_LPF=1
        )
    endif()
    target_link_libraries(${target} PRIVATE acmf_host_fakes Threads::Threads)

    add_test(NAME ${target} COMMAND ${target})
    set_tests_properties(${target} PROPERTIES TIMEOUT 15)
endfunction()

add_acmf_host_suite(acmf_core_host_tests core/test_main.c
    ${CMAKE_CURRENT_SOURCE_DIR}/core/test_acmf_core.c
    ${CMAKE_CURRENT_SOURCE_DIR}/core/test_acmf_capture.c
    ${CMAKE_CURRENT_SOURCE_DIR}/core/test_acmf_loopback.c
    ${CMAKE_CURRENT_SOURCE_DIR}/core/test_audio_resample.c
    ${ACMF_ROOT}/acmf.c
    ${ACMF_ROOT}/utils/audio_resample.c
)
add_library(acmf_adc_stereo OBJECT ${ACMF_ROOT}/card/card_adc.c)
target_include_directories(acmf_adc_stereo BEFORE PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/fakes/include
)
target_include_directories(acmf_adc_stereo PRIVATE ${ACMF_ROOT})
target_compile_definitions(acmf_adc_stereo PRIVATE
    ${ACMF_COMMON_DEFINES}
    CONFIG_ACMF_CARD_ADC=1
    CONFIG_LISA_AUDIO_RECORD_MIC0_ENABLE=1
    CONFIG_LISA_AUDIO_RECORD_MIC1_ENABLE=1
    acmf_card_adc_init=acmf_card_adc_stereo_init
)

add_library(acmf_adc_mic0 OBJECT ${ACMF_ROOT}/card/card_adc.c)
target_include_directories(acmf_adc_mic0 BEFORE PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/fakes/include
)
target_include_directories(acmf_adc_mic0 PRIVATE ${ACMF_ROOT})
target_compile_definitions(acmf_adc_mic0 PRIVATE
    ${ACMF_COMMON_DEFINES}
    CONFIG_ACMF_CARD_ADC=1
    CONFIG_LISA_AUDIO_RECORD_MIC0_ENABLE=1
    acmf_card_adc_init=acmf_card_adc_mic0_init
)

add_library(acmf_adc_mic1 OBJECT ${ACMF_ROOT}/card/card_adc.c)
target_include_directories(acmf_adc_mic1 BEFORE PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/fakes/include
)
target_include_directories(acmf_adc_mic1 PRIVATE ${ACMF_ROOT})
target_compile_definitions(acmf_adc_mic1 PRIVATE
    ${ACMF_COMMON_DEFINES}
    CONFIG_ACMF_CARD_ADC=1
    CONFIG_LISA_AUDIO_RECORD_MIC1_ENABLE=1
    acmf_card_adc_init=acmf_card_adc_mic1_init
)

add_library(acmf_bt_a2dp_only OBJECT ${ACMF_ROOT}/acmf_bt.c)
target_include_directories(acmf_bt_a2dp_only BEFORE PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/fakes/include
)
target_include_directories(acmf_bt_a2dp_only PRIVATE ${ACMF_ROOT})
target_compile_definitions(acmf_bt_a2dp_only PRIVATE
    ${ACMF_COMMON_DEFINES}
    BT_CALL_PRESENT=0
    acmf_bt_set_profile=acmf_bt_a2dp_set_profile
    acmf_bt_get_profile=acmf_bt_a2dp_get_profile
    acmf_bt_get_profile_for_reconfigure=acmf_bt_a2dp_get_profile_for_reconfigure
    acmf_bt_callback_enter=acmf_bt_a2dp_callback_enter
    acmf_bt_callback_exit=acmf_bt_a2dp_callback_exit
    acmf_bt_set_profile_caps=acmf_bt_a2dp_set_profile_caps
    acmf_bt_get_profile_caps=acmf_bt_a2dp_get_profile_caps
    acmf_bt_register=acmf_bt_a2dp_register
    acmf_bt_unregister=acmf_bt_a2dp_unregister
    acmf_bt_stop_stream=acmf_bt_a2dp_stop_stream
    acmf_bt_prepare_a2dp_async=acmf_bt_a2dp_prepare_a2dp_async
    acmf_bt_cancel_a2dp_prepare=acmf_bt_a2dp_cancel_a2dp_prepare
    acmf_bt_set_route_lost_callback=acmf_bt_a2dp_set_route_lost_callback
)

add_acmf_host_suite(acmf_adapters_host_tests adapters/test_main.c
    ${CMAKE_CURRENT_SOURCE_DIR}/fakes/fake_bt_audio.c
    ${CMAKE_CURRENT_SOURCE_DIR}/fakes/fake_lisa_device.c
    ${CMAKE_CURRENT_SOURCE_DIR}/fakes/fake_lisa_audio.c
    ${CMAKE_CURRENT_SOURCE_DIR}/fakes/fake_lisa_i2s.c
    ${CMAKE_CURRENT_SOURCE_DIR}/adapters/test_card_adc.c
    ${CMAKE_CURRENT_SOURCE_DIR}/adapters/test_card_dac.c
    ${CMAKE_CURRENT_SOURCE_DIR}/adapters/test_card_i2s.c
    ${CMAKE_CURRENT_SOURCE_DIR}/adapters/test_card_bt.c
    ${CMAKE_CURRENT_SOURCE_DIR}/adapters/test_acmf_bt.c
    $<TARGET_OBJECTS:acmf_bt_a2dp_only>
    ${ACMF_ROOT}/acmf.c
    ${ACMF_ROOT}/utils/audio_resample.c
    ${ACMF_ROOT}/card/card_adc.c
    ${ACMF_ROOT}/card/card_dac.c
    ${ACMF_ROOT}/card/card_i2s.c
    ${ACMF_ROOT}/card/card_bt.c
    ${ACMF_ROOT}/acmf_bt.c
    $<TARGET_OBJECTS:acmf_adc_stereo>
    $<TARGET_OBJECTS:acmf_adc_mic0>
    $<TARGET_OBJECTS:acmf_adc_mic1>
)
target_compile_definitions(acmf_adapters_host_tests PRIVATE
    ACMF_HOST_TEST=1
    CONFIG_ACMF_CARD_ADC=1
    CONFIG_ACMF_CARD_DAC=1
    CONFIG_ACMF_CARD_I2S=1
    CONFIG_ACMF_BT_PROFILE=1
)
target_include_directories(acmf_adapters_host_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../../../components/lisa_bt_audio_framework/bt_source
    ${CMAKE_CURRENT_SOURCE_DIR}/../../../components/lisa_bt_audio_framework/core
)
# Adapter coverage intentionally exercises bounded thread and callback-drain paths.
# Its per-case deadlock checks remain at 500 ms; allow scheduling headroom for the
# complete suite without changing the timeout of unrelated host test targets.
set_tests_properties(acmf_adapters_host_tests PROPERTIES TIMEOUT 30)
add_acmf_host_suite(acmf_dac_tuner_host_tests dac_tuner/test_main.c
    ${CMAKE_CURRENT_SOURCE_DIR}/fakes/fake_tunner_api.c
    ${CMAKE_CURRENT_SOURCE_DIR}/dac_tuner/test_card_dac_tuner.c
    ${ACMF_ROOT}/acmf.c
    ${ACMF_ROOT}/utils/audio_resample.c
    ${ACMF_ROOT}/card/card_dac.c
)
target_compile_definitions(acmf_dac_tuner_host_tests PRIVATE
    CONFIG_ACMF_CARD_DAC_USE_TUNNER=1
    CONFIG_ACMF_TUNNER_AUDIO_PLAY=1
    CONFIG_ACOMP_TUNER=1
)
add_acmf_host_suite(acmf_tuner_host_tests tuner/test_main.c
    ${CMAKE_CURRENT_SOURCE_DIR}/fakes/fake_freertos.c
    ${CMAKE_CURRENT_SOURCE_DIR}/fakes/fake_acomp_tuner.c
    ${CMAKE_CURRENT_SOURCE_DIR}/fakes/fake_lisa_device.c
    ${CMAKE_CURRENT_SOURCE_DIR}/fakes/fake_lisa_audio.c
    ${CMAKE_CURRENT_SOURCE_DIR}/tuner/test_fake_runtime.c
    ${CMAKE_CURRENT_SOURCE_DIR}/tuner/test_tuner_support.c
    ${CMAKE_CURRENT_SOURCE_DIR}/tuner/test_tuner_policy.c
    ${CMAKE_CURRENT_SOURCE_DIR}/tuner/test_tuner_lifecycle.c
    ${CMAKE_CURRENT_SOURCE_DIR}/tuner/test_tuner_streams.c
    ${CMAKE_CURRENT_SOURCE_DIR}/tuner/test_tuner_failures.c
    ${ACMF_ROOT}/utils/tunner/tunner_audio_play.c
)
target_compile_options(acmf_tuner_host_tests PRIVATE
    -Wno-unused-parameter
)

add_executable(vintf_lifecycle_host_tests
    ${CMAKE_CURRENT_SOURCE_DIR}/vintf/test_vintf_lifecycle.c
    ${CMAKE_CURRENT_SOURCE_DIR}/vintf/fake_vintf_dependencies.c
    ${CMAKE_CURRENT_SOURCE_DIR}/fakes/fake_freertos.c
    ${UNITY_ROOT}/unity.c
    ${CMAKE_CURRENT_SOURCE_DIR}/../../../components/lisa_bt_audio_framework/bt_source/bt_audio_interface_virtual.c
    ${CMAKE_CURRENT_SOURCE_DIR}/../../../components/lisa_bt_audio_framework/core/bt_audio_stream_lifecycle.c
)
target_include_directories(vintf_lifecycle_host_tests BEFORE PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../../../components/lisa_bt_audio_framework/bt_source
    ${CMAKE_CURRENT_SOURCE_DIR}/vintf/fakes/include
)
target_include_directories(vintf_lifecycle_host_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/vintf
    ${CMAKE_CURRENT_SOURCE_DIR}/../../../components/lisa_bt_audio_framework/core
    ${CMAKE_CURRENT_SOURCE_DIR}/../../../components/lisa_bt_audio_framework/codecs
    ${UNITY_ROOT}
)
target_compile_definitions(vintf_lifecycle_host_tests PRIVATE
    _POSIX_C_SOURCE=200809L
    BT_VINTF_HOST_TEST=1
    CONFIG_AUDIO_CODEC_SBC=1
    CONFIG_LISA_BT_AUDIO_ENCODE_TASK_STACK_SIZE=1024
    CONFIG_LISA_BT_AUDIO_ENCODE_TASK_PRIORITY=1
    CONFIG_LOG=0
)
target_compile_options(vintf_lifecycle_host_tests PRIVATE
    -ffunction-sections
    -fdata-sections
    -Wno-unused-parameter
)
target_link_options(vintf_lifecycle_host_tests PRIVATE -Wl,--gc-sections)
target_link_libraries(vintf_lifecycle_host_tests PRIVATE
    acmf_host_fakes
    Threads::Threads
)
add_test(NAME vintf_lifecycle_host_tests COMMAND vintf_lifecycle_host_tests)
set_tests_properties(vintf_lifecycle_host_tests PROPERTIES TIMEOUT 15)
target_include_directories(acmf_tuner_host_tests BEFORE PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/fakes/tuner_include
)
target_compile_definitions(acmf_tuner_host_tests PRIVATE
    CONFIG_ACMF_TUNNER_AUDIO_PLAY=1
    CONFIG_ACMF_TUNNER_AUDIO_BUFFER_MS=16
    CONFIG_ACOMP_TUNER=1
    CONFIG_ACOMP_TUNER_STREAM_BUFFER_SIZE=2560
    CONFIG_ACOMP_TUNER_STREAM_NUM_DESCS=16
)

acmf_add_coverage_target(
    acmf_core_host_tests
    acmf_adapters_host_tests
    acmf_dac_tuner_host_tests
    acmf_tuner_host_tests
    vintf_lifecycle_host_tests
)
