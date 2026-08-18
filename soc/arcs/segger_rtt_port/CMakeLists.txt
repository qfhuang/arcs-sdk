# Copyright (c) 2025, LISTENAI
# SPDX-License-Identifier: Apache-2.0
#
# ARCS 的 SEGGER RTT 芯片适配层。上游代码见 modules/segger_rtt/。

if(NOT CONFIG_SUPPORT_SEGGER_RTT)
    return()
endif()

# 段放置。SORT_KEY 沿用迁移前 arcs HAL 内的 "20-hal"，纯粹是保留出处，
# 对最终地址没有影响：同槽的另一个片段 ipc-shared.ld 把段放进 IPC_RAM 区
# （0x2004e000），与 .segger_rtt 所在的 RAM 区各有独立的 location counter，
# 两者先后顺序不改变任何地址。
#
# arcs_evb 实测：SORT_KEY 取 "20-hal" 或 "10-soc"，_SEGGER_RTT 均为
# 0x20011f00。语义上本目录已属 SoC 层，改用 "10-soc" 与 VenusA 对齐亦可。
listenai_add_linker_section(FILE ${CMAKE_CURRENT_SOURCE_DIR}/segger-rtt.ld
                            SLOT POST_DATA SORT_KEY "20-hal")

# ARCS 的 range_is_cacheable() 无条件返回 0（soc/arcs/common/startup/cache_ap.c），
# 且启动时对 WIFI_RAM~PSRAM 区间显式设非缓存，RTT 缓冲区对探针天然可见，
# 无需 cache line 对齐或非缓存别名地址。
#
# 迁移前 ARCS 侧未登记 SCATZERO，.segger_rtt 上电后为随机残留值，依赖
# SEGGER_RTT_Init() 主动初始化。此处保持原行为不变，避免引入非预期差异；
# 如需与 VenusA 对齐（热复位后不残留旧魔数），追加：
#   listenai_add_linker_scatter(SCATZERO .segger_rtt)
