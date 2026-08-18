# Copyright (c) 2025, LISTENAI
# SPDX-License-Identifier: Apache-2.0
#
# SEGGER RTT（上游 v3.60e），与 SoC 无关。
#
# 源码基本保持上游原样，有两处差异，升级时都要注意：
#   1. SEGGER_RTT.c 控制块定义处带一行就地添加的
#      __attribute__((aligned(4), section(".segger_rtt")))，需保留；
#   2. SEGGER_RTT_Syscalls_GCC.c 的 _write / _write_r 函数体是注释掉的，
#      该文件不定义任何符号，编译与否对产物无影响。
# 详见本目录 README.md。
# 芯片相关的内容由各 SoC 的 port 目录提供，通过以下方式注入：
#
#   - 段放置与 SORT_KEY：各 SoC 用 listenai_add_linker_section 注册
#     自己的 segger-rtt.ld，段名统一为 .segger_rtt
#   - cache 属性：SRAM 可缓存的 SoC 需定义
#     SEGGER_RTT_CPU_CACHE_LINE_SIZE / SEGGER_RTT_UNCACHED_OFF
#     （上游 SEGGER_RTT_Conf.h 已预留这两个扩展点）
#   - 启动清零：需要时由各 SoC 用 listenai_add_linker_scatter(SCATZERO ...)
#
# SoC 侧追加编译定义的方式：
#   target_compile_definitions(segger_rtt PRIVATE <MACRO>=<VALUE>)

if(NOT CONFIG_SUPPORT_SEGGER_RTT)
    return()
endif()

listenai_library_named(segger_rtt)

listenai_library_sources(
    SEGGER_RTT.c
    SEGGER_RTT_printf.c
)

# SEGGER_RTT_Syscalls_GCC.c 与 SEGGER_SYSVIEW.c 不参与编译，原因见 README.md。

# 头文件全局可见：system/log/lisa_log_backend_segger_rtt.c 需要 SEGGER_RTT.h
listenai_include_directories(include)

# 缓冲区尺寸与工作模式只对 RTT 自身源码有意义，用 PRIVATE 避免污染全局宏空间。
# BUFFER_SIZE_UP / BUFFER_SIZE_DOWN 是极通用的名字，仓库内 tinyusb 与
# TraceRecorder 各自携带的 RTT 副本也用 #ifndef 保护同名宏，若定义为全局
# -D 会连带改写它们的缓冲区配置。
target_compile_definitions(segger_rtt PRIVATE
    BUFFER_SIZE_UP=${CONFIG_SEGGER_RTT_BUFFER_SIZE_UP}
    BUFFER_SIZE_DOWN=${CONFIG_SEGGER_RTT_BUFFER_SIZE_DOWN}
    SEGGER_RTT_MODE_DEFAULT=${CONFIG_SEGGER_RTT_MODE_DEFAULT}
    SEGGER_RTT_SECTION=\".segger_rtt\"
)
