# Copyright (c) 2025, LISTENAI
# SPDX-License-Identifier: Apache-2.0
#
# VenusA 的 SEGGER RTT 芯片适配层。上游代码见 modules/segger_rtt/。

if(NOT CONFIG_SUPPORT_SEGGER_RTT)
    return()
endif()

# 段放置。SORT_KEY 取 "10-soc" 是按层级语义命名（本目录属 SoC 层）。
# 目前 VenusA 的 POST_DATA 槽内只有这一个片段，该键值对最终地址没有影响；
# 将来本槽出现第二个片段时才会起排序作用。
#
# 注意与 ARCS 不一致：soc/arcs/segger_rtt_port 用的是 "20-hal"，那是为了
# 保持迁移前的相对位置（排在 ipc-shared.ld 之后）与控制块地址不变，属历史
# 兼容，不是层级语义。两者的差异当前无实际影响，见该文件注释。
listenai_add_linker_section(FILE ${CMAKE_CURRENT_SOURCE_DIR}/segger-rtt.ld
                            SLOT POST_DATA SORT_KEY "10-soc")

# .segger_rtt 声明为 NOLOAD，镜像中无初值，登记进 scatter 表由启动代码清零，
# 语义与 .bss 一致。避免热复位后残留的旧魔数与旧数据被探针误读。
listenai_add_linker_scatter(SCATZERO .segger_rtt)

# VenusA 在 soc_init() 中把整个 512KB SRAM 物理窗口设为 non-cacheable
# （soc.c 中 non_cacheable_region_enable_1，先于 HAL_EnableDCache 执行），
# RTT 缓冲区天然对探针可见，无需 cache line 对齐或非缓存别名地址。
# 若将来某 SoC 的 SRAM 可缓存，在此定义 SEGGER_RTT_CPU_CACHE_LINE_SIZE
# 与 SEGGER_RTT_UNCACHED_OFF 即可（上游 Conf.h 已预留）。
