/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdint.h>

#include "lisa_device.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 软件 SPI 的一个 GPIO 引脚
 */
typedef struct {
    lisa_device_t *gpio_dev;
    uint32_t pin;
} lisa_spi_sw_pin_t;

/**
 * @brief 软件 SPI IO 配置
 *
 * SCLK、MOSI 必须配置；MISO 和 CS 可选。所有有效引脚必须互不相同，
 * 当前实现为标准 4-wire SPI，不支持 MOSI/MISO 共用 SDIO。CS 固定低电平有效。
 * 当通用 SPI 配置使用 LISA_SPI_FLAG_HARDWARE_CS 时，CS 必须配置，
 * 并由软件 SPI 驱动在每次传输前后自动控制。
 */
typedef struct {
    lisa_spi_sw_pin_t sclk;
    lisa_spi_sw_pin_t mosi;
    lisa_spi_sw_pin_t miso;
    lisa_spi_sw_pin_t cs;
} lisa_spi_sw_io_config_t;

/**
 * @brief 配置软件 SPI 使用的 GPIO
 *
 * @param dev 软件 SPI 设备
 * @param config SCLK、MOSI、可选 MISO 和可选 CS 配置
 * @return LISA_DEVICE_OK 配置成功
 * @return LISA_DEVICE_ERR_INVALID 参数、设备类型或引脚配置无效
 * @return LISA_DEVICE_ERR_NOT_READY GPIO 设备未就绪
 * @return 其他 GPIO 配置错误
 */
int lisa_spi_sw_configure_io(lisa_device_t *dev, const lisa_spi_sw_io_config_t *config);

#ifdef __cplusplus
}
#endif
