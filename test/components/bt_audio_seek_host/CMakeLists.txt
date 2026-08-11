cmake_minimum_required(VERSION 3.20)
project(bt_audio_seek_host_tests C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

set(BT_AUDIO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../../components/lisa_bt_audio_framework")

enable_testing()

add_executable(bt_audio_seek_host_tests
    test_bt_audio_seek.c
    "${BT_AUDIO_ROOT}/bt_source/bt_audio_interface_virtual.c"
    "${BT_AUDIO_ROOT}/core/bt_audio_stream_lifecycle.c"
)

target_include_directories(bt_audio_seek_host_tests BEFORE PRIVATE
    fakes
)
target_include_directories(bt_audio_seek_host_tests PRIVATE
    "${BT_AUDIO_ROOT}"
    "${BT_AUDIO_ROOT}/bt_source"
    "${BT_AUDIO_ROOT}/core"
    "${BT_AUDIO_ROOT}/codecs"
)
target_compile_definitions(bt_audio_seek_host_tests PRIVATE
    CONFIG_AUDIO_CODEC_SBC=1
    CONFIG_LISA_BT_AUDIO_ENCODE_TASK_STACK_SIZE=1024
    CONFIG_LISA_BT_AUDIO_ENCODE_TASK_PRIORITY=1
    BT_USE_ASIC_CVSD=0
)
target_compile_options(bt_audio_seek_host_tests PRIVATE
    -Wall -Wextra -Werror
    -Wno-unused-parameter
)

add_test(NAME bt_audio_seek_host_tests COMMAND bt_audio_seek_host_tests)
