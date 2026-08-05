/*
 * Copyright (c) 2025, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file main.c
 * @brief LISA I2C 基础扫描示例
 *
 * 演示内容：
 * 1. 初始化 I2C 设备并配置速率
 * 2. 通过 IOMUX 将引脚切换为 I2C 功能
 * 3. 遍历 7 位地址空间并检测 ACK
 */

 
#define LOG_TAG "sample"
#include <lisa_log.h>

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include "lisa_device.h"
#include "lisa_i2c.h"
#include "IOMuxManager.h"
#include "pinmux.h"

/*
    按板型重定向对应 I2C 控制器的 pinmux 配置。

    I2C 驱动初始化时会自动调用对应的 lisa_i2c0_pinmux() 或
    lisa_i2c1_pinmux()；这里通过强符号覆盖板级 weak 实现，确保示例使用的
    SDA/SCL 引脚与日志输出保持一致。
*/
#if defined(CONFIG_BOARD_ARCS_EVB)
#define I2C_DEVICE       "i2c0"
#define I2C_LOG_NAME     "I2C0"
#define I2C_LOG_PORT     "PA"
#define IIC0_GPIO_SCL    23
#define IIC0_GPIO_SDA    22

void lisa_i2c0_pinmux()
{
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, IIC0_GPIO_SDA, CSK_IOMUX_FUNC_ALTER8);
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, IIC0_GPIO_SCL, CSK_IOMUX_FUNC_ALTER8);
}
#elif defined(CONFIG_BOARD_VENUSA_RD_EVB)
#define I2C_DEVICE       "i2c1"
#define I2C_LOG_NAME     "I2C1"
#define I2C_LOG_PORT     "PB"
#define IIC1_GPIO_SCL    2
#define IIC1_GPIO_SDA    1

void lisa_i2c1_pinmux()
{
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_B, IIC1_GPIO_SDA, CSK_IOMUX_FUNC_ALTER8);
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_B, IIC1_GPIO_SCL, CSK_IOMUX_FUNC_ALTER8);
}
#else
#error "lisa_i2c_slave_scan supports only arcs_evb and venusa_rd_evb"
#endif

static bool probe_address(lisa_device_t *dev, uint8_t addr)
{
    lisa_i2c_msg_t msg = {
        .addr = addr,
        .flags = LISA_I2C_FLAG_NONE,
        .len = 0,
        .buf = NULL,
    };
    return lisa_i2c_transfer(dev, &msg, 1) == LISA_DEVICE_OK;
}

int main(int argc, char **argv)
{
    LISA_LOGI(LOG_TAG, "=== LISA I2C bus scan example ===");

    /* 引脚复用配置已由驱动初始化时自动完成（调用上方对应的 pinmux 重写函数）。 */
#if defined(CONFIG_BOARD_ARCS_EVB)
    LISA_LOGI(LOG_TAG, "%s SDA@%s%02d / SCL@%s%02d configured",
              I2C_LOG_NAME, I2C_LOG_PORT, IIC0_GPIO_SDA,
              I2C_LOG_PORT, IIC0_GPIO_SCL);
#elif defined(CONFIG_BOARD_VENUSA_RD_EVB)
    LISA_LOGI(LOG_TAG, "%s SDA@%s%02d / SCL@%s%02d configured",
              I2C_LOG_NAME, I2C_LOG_PORT, IIC1_GPIO_SDA,
              I2C_LOG_PORT, IIC1_GPIO_SCL);
#endif

    lisa_device_t *i2c_dev = lisa_device_get(I2C_DEVICE);
    if (!lisa_device_ready(i2c_dev)) {
        LISA_LOGE(LOG_TAG, "Error: %s device not ready", I2C_DEVICE);
        return -1;
    }
    LISA_LOGI(LOG_TAG, "%s device ready", I2C_DEVICE);

    lisa_i2c_config_t cfg = {
        .speed = LISA_I2C_SPEED_STANDARD,
        .master_mode = true,
        .slave_addr = 0,
    };

    if (lisa_i2c_configure(i2c_dev, &cfg) != LISA_DEVICE_OK) {
        LISA_LOGE(LOG_TAG, "Error: failed to configure I2C bus");
        return -1;
    }

    LISA_LOGI(LOG_TAG, "Start scanning I2C bus...");

    uint32_t found = 0;
    for (uint8_t addr = 1; addr < 0x80; addr++) {
        if (probe_address(i2c_dev, addr)) {
            LISA_LOGI(LOG_TAG, "Found I2C device at address: 0x%02X", addr);
            found++;
        }
    }

    if (found == 0) {
        LISA_LOGW(LOG_TAG, "No I2C devices detected");
    }
    LISA_LOGI(LOG_TAG, "I2C bus scan finished");

    return 0;
}
