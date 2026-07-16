/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file main.c
 * @brief LISA 软件 9-bit SPI 发送示例
 *
 * 使用 PA10、PA11、PA12 分别模拟 SCLK、MOSI 和低有效 CS
 */

#define LOG_TAG "sample"
#include <lisa_log.h>

#include <stdint.h>

#include "IOMuxManager.h"
#include "lisa_device.h"
#include "lisa_spi.h"

#define SW_SPI_DEVICE_NAME "spi_sw0" /** 软件 SPI 设备名称 */
#define GPIO_DEVICE_NAME   "gpioa"   /** GPIO 设备名称 */

#define SW_SPI_SCLK_PIN 10U    /** 软件 SPI 时钟引脚 */
#define SW_SPI_MOSI_PIN 11U    /** 软件 SPI 数据输出引脚 */
#define SW_SPI_CS_PIN   12U    /** 软件 SPI 片选引脚 */
#define SW_SPI_FREQ_HZ  62500U /** 软件 SPI 目标时钟频率 */

#define ARRAY_SIZE(array) (sizeof(array) / sizeof((array)[0])) /** 获取数组元素数量 */

/**
 * @brief 将示例使用的 PA10、PA11、PA12 配置为 GPIOA
 *  为满足不同板型示例场景，重定向设备的pinmux配置
 */
#if defined(CONFIG_BOARD_ARCS_EVB) || defined(CONFIG_BOARD_VENUSA_RD_EVB)
void lisa_gpioa_pinmux(void)
{
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, SW_SPI_SCLK_PIN, CSK_IOMUX_FUNC_DEFAULT);
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, SW_SPI_MOSI_PIN, CSK_IOMUX_FUNC_DEFAULT);
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, SW_SPI_CS_PIN, CSK_IOMUX_FUNC_DEFAULT);
}
#endif

/**
 * @brief 软件 9-bit SPI 示例入口
 *
 * @param argc 命令行参数数量
 * @param argv 命令行参数数组
 * @return 0 示例执行成功
 * @return -1 设备获取、配置或传输失败
 */
int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    LOGI("=== LISA software 9-bit SPI example ===");

    /* 获取软件 SPI 和 GPIOA 设备 */
    lisa_device_t *spi_dev = lisa_device_get(SW_SPI_DEVICE_NAME);
    if (!lisa_device_ready(spi_dev)) {
        LOGE("Software SPI device is not ready: %s", SW_SPI_DEVICE_NAME);
        return -1;
    }

    lisa_device_t *gpio_dev = lisa_device_get(GPIO_DEVICE_NAME);
    if (!lisa_device_ready(gpio_dev)) {
        LOGE("GPIO device is not ready: %s", GPIO_DEVICE_NAME);
        return -1;
    }

    /* 配置单向发送所需的 SCLK、MOSI 和自动片选 CS，不配置 MISO */
    const lisa_spi_sw_io_config_t io_config = {
        .sclk = {.gpio_dev = gpio_dev, .pin = SW_SPI_SCLK_PIN},
        .mosi = {.gpio_dev = gpio_dev, .pin = SW_SPI_MOSI_PIN},
        .miso = {0},
        .cs = {.gpio_dev = gpio_dev, .pin = SW_SPI_CS_PIN},
    };
    int ret = lisa_spi_sw_configure_io(spi_dev, &io_config);
    if (ret != LISA_DEVICE_OK) {
        LOGE("Configure software SPI IO failed: %d", ret);
        return -1;
    }
    LOGI("Software SPI pins: SCLK=PA10, MOSI=PA11, CS=PA12");

    /* 使用 Mode 0 和 MSB first 发送 9-bit 数据帧 */
    lisa_spi_config_t spi_config = LISA_SPI_CONFIG_DEFAULT();
    spi_config.frequency = SW_SPI_FREQ_HZ;
    spi_config.mode = LISA_SPI_MODE_0;
    spi_config.bit_order = LISA_SPI_BIT_ORDER_MSB_FIRST;
    spi_config.data_bits = 9U;
    spi_config.flags = LISA_SPI_FLAG_HARDWARE_CS;
    spi_config.master_mode = true;
    spi_config.tx_transfer_mode = LISA_SPI_SOFTWARE_TRANSFER;
    spi_config.rx_transfer_mode = LISA_SPI_SOFTWARE_TRANSFER;

    ret = lisa_spi_configure(spi_dev, &spi_config);
    if (ret != LISA_DEVICE_OK) {
        LOGE("Configure software SPI failed: %d", ret);
        return -1;
    }
    LOGI("Software SPI configured: mode=0, frequency=%u Hz, data_bits=9", SW_SPI_FREQ_HZ);

    /** 9-bit 数据帧数组，每个元素使用 uint16_t 存储且仅低 9 位有效 */
    static const uint16_t tx_frames[] = {
        0x011U,
        0x122U,
        0x055U,
        0x1AAU,
    };

    /* len 表示数据帧数量，不是 tx_frames 的字节数 */
    ret = lisa_spi_write(spi_dev, (const uint8_t *)tx_frames, ARRAY_SIZE(tx_frames));
    if (ret != LISA_DEVICE_OK) {
        LOGE("Software SPI transfer failed: %d", ret);
        return -1;
    }

    LOGI("Software SPI transfer success: %u frames", (unsigned int)ARRAY_SIZE(tx_frames));
    LOGI("Software 9-bit SPI example passed");

    return 0;
}
