/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file st7701s_lcd.h
 * @brief ST7701S RGB LCD 面板初始化（自包含，软件模拟 SPI）
 *
 * 本模块仅服务于本示例，用软件模拟 3 线 SPI 向 ST7701S 打入厂家初始化
 * 序列，使 RGB 屏能正常显示。不依赖 lisa_display 驱动。
 *
 * 注意: 初始化序列仅在 P0397BR009-V5 RGB屏测试过, 其他屏请参考厂商提供的初始化序列。
 */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 初始化 ST7701S 面板。
 *
 * 完成 SPI 引脚配置、RST 复位脉冲，并逐条下发厂家初始化序列。
 * 应在 lisa_rgb_setup()/lisa_rgb_start() 之前调用一次。
 */
void st7701s_lcd_init(void);

#ifdef __cplusplus
}
#endif
