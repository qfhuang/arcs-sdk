/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file lisa_spi_sw.c
 * @brief 基于 LISA GPIO 的平台无关软件 SPI 主机实现
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "lisa_device.h"
#include "lisa_gpio.h"
#include "lisa_mutex.h"
#include "lisa_spi.h"
#include "systick.h"

#define LOG_TAG "spi.sw"
#include <lisa_log.h>

/** 软件 SPI 私有运行状态 */
typedef struct {
    lisa_spi_sw_io_config_t io;       /** 运行时 GPIO 配置 */
    lisa_spi_config_t current_config; /** 当前 SPI 总线配置 */
    lisa_mutex_t *transfer_mutex;     /** 传输与重配置互斥锁 */
    uint32_t half_period_us;          /** 时钟半周期微秒数 */
    bool io_configured;               /** GPIO 是否已配置 */
    bool configured;                  /** SPI 总线参数是否已配置 */
} lisa_spi_sw_priv_t;

static lisa_spi_sw_priv_t spi_sw0_priv; /** spi_sw0 私有运行状态 */
static const lisa_spi_api_t sw_spi_api; /** 软件 SPI 设备 API */

/**
 * @brief 检查软件 SPI 引脚及其 GPIO 设备是否就绪
 *
 * @param pin 软件 SPI 引脚配置
 * @return true 引脚已配置且 GPIO 设备就绪
 * @return false 引脚未配置或 GPIO 设备未就绪
 */
static bool sw_spi_pin_ready(const lisa_spi_sw_pin_t *pin)
{
    return pin->gpio_dev && lisa_device_ready(pin->gpio_dev);
}

/**
 * @brief 判断两个软件 SPI 引脚是否指向同一 GPIO
 *
 * @param left 第一个引脚配置
 * @param right 第二个引脚配置
 * @return true 两个有效引脚指向同一 GPIO
 * @return false 任一引脚无效或两个引脚不同
 */
static bool sw_spi_same_pin(const lisa_spi_sw_pin_t *left, const lisa_spi_sw_pin_t *right)
{
    return left->gpio_dev && right->gpio_dev && left->gpio_dev == right->gpio_dev && left->pin == right->pin;
}

/**
 * @brief 设置软件 SPI 输出引脚电平
 *
 * @param pin 输出引脚配置
 * @param level 输出电平
 * @return LISA_DEVICE_OK 设置成功
 * @return LISA_DEVICE_ERR_IO GPIO 写入失败
 */
static int sw_spi_pin_write(const lisa_spi_sw_pin_t *pin, uint32_t level)
{
    int ret = lisa_gpio_write_pin(pin->gpio_dev, pin->pin, level ? LISA_GPIO_HIGH : LISA_GPIO_LOW);
    return ret == LISA_DEVICE_OK ? LISA_DEVICE_OK : LISA_DEVICE_ERR_IO;
}

/**
 * @brief 读取软件 SPI 输入引脚电平
 *
 * @param pin 输入引脚配置
 * @return 0 引脚为低电平
 * @return 1 引脚为高电平
 * @return LISA_DEVICE_ERR_IO GPIO 读取失败
 */
static int sw_spi_pin_read(const lisa_spi_sw_pin_t *pin)
{
    int ret = lisa_gpio_read_pin(pin->gpio_dev, pin->pin);
    return ret < 0 ? LISA_DEVICE_ERR_IO : (ret ? 1 : 0);
}

/**
 * @brief 延时一个软件 SPI 时钟半周期
 *
 * @param priv 软件 SPI 私有运行状态
 */
static inline void sw_spi_delay(const lisa_spi_sw_priv_t *priv)
{
    SysTick_Delay_Us(priv->half_period_us);
}

/**
 * @brief 从发送缓冲区加载一个 SPI 数据帧
 *
 * @param buf 发送缓冲区
 * @param index 帧索引
 * @param data_bits 数据帧位宽
 * @return 加载后的低 8 位或低 9 位数据
 *
 * @note 8-bit 帧使用 uint8_t 存储，9-bit 帧使用 uint16_t 存储
 */
static uint16_t sw_spi_load_frame(const uint8_t *buf, uint32_t index, uint8_t data_bits)
{
    if (data_bits == 8U) {
        return buf[index];
    }

    uint16_t frame;
    memcpy(&frame, buf + index * sizeof(uint16_t), sizeof(frame));
    return frame & 0x01FFU;
}

/**
 * @brief 将接收数据帧写入接收缓冲区
 *
 * @param buf 接收缓冲区
 * @param index 帧索引
 * @param data_bits 数据帧位宽
 * @param frame 待写入的数据帧
 *
 * @note 8-bit 帧使用 uint8_t 存储，9-bit 帧使用 uint16_t 存储
 */
static void sw_spi_store_frame(uint8_t *buf, uint32_t index, uint8_t data_bits, uint16_t frame)
{
    if (data_bits == 8U) {
        buf[index] = (uint8_t)frame;
        return;
    }

    frame &= 0x01FFU;
    memcpy(buf + index * sizeof(uint16_t), &frame, sizeof(frame));
}

/**
 * @brief 交换一个 SPI 数据帧
 *
 * @param priv 软件 SPI 私有运行状态
 * @param tx_frame 待发送的数据帧
 * @param rx_frame 接收数据帧输出地址，传入 NULL 时不采样 MISO
 * @return LISA_DEVICE_OK 交换成功
 * @return LISA_DEVICE_ERR_IO GPIO 操作失败
 */
static int sw_spi_exchange_frame(lisa_spi_sw_priv_t *priv, uint16_t tx_frame, uint16_t *rx_frame)
{
    const uint8_t bits = priv->current_config.data_bits;
    const bool cpol = priv->current_config.mode == LISA_SPI_MODE_2 || priv->current_config.mode == LISA_SPI_MODE_3;
    const bool cpha = priv->current_config.mode == LISA_SPI_MODE_1 || priv->current_config.mode == LISA_SPI_MODE_3;
    const uint32_t idle = cpol ? LISA_GPIO_HIGH : LISA_GPIO_LOW;
    const uint32_t active = idle ? LISA_GPIO_LOW : LISA_GPIO_HIGH;
    uint16_t received = 0U;

    for (uint8_t i = 0; i < bits; i++) {
        uint8_t bit_index =
            priv->current_config.bit_order == LISA_SPI_BIT_ORDER_LSB_FIRST ? i : (uint8_t)(bits - 1U - i);
        uint32_t tx_bit = (tx_frame >> bit_index) & 1U;
        int ret;

        if (!cpha) {
            /* CPHA=0 在 leading edge 前建立数据，并在 leading edge 采样 */
            ret = sw_spi_pin_write(&priv->io.mosi, tx_bit);
            if (ret != LISA_DEVICE_OK) {
                return ret;
            }
            sw_spi_delay(priv);

            ret = sw_spi_pin_write(&priv->io.sclk, active);
            if (ret != LISA_DEVICE_OK) {
                return ret;
            }
            if (rx_frame) {
                ret = sw_spi_pin_read(&priv->io.miso);
                if (ret < 0) {
                    return ret;
                }
                received |= (uint16_t)ret << bit_index;
            }
            sw_spi_delay(priv);

            ret = sw_spi_pin_write(&priv->io.sclk, idle);
        } else {
            /* CPHA=1 在 leading edge 更新数据，并在 trailing edge 采样 */
            ret = sw_spi_pin_write(&priv->io.sclk, active);
            if (ret != LISA_DEVICE_OK) {
                return ret;
            }
            ret = sw_spi_pin_write(&priv->io.mosi, tx_bit);
            if (ret != LISA_DEVICE_OK) {
                return ret;
            }
            sw_spi_delay(priv);

            ret = sw_spi_pin_write(&priv->io.sclk, idle);
            if (ret != LISA_DEVICE_OK) {
                return ret;
            }
            if (rx_frame) {
                ret = sw_spi_pin_read(&priv->io.miso);
                if (ret < 0) {
                    return ret;
                }
                received |= (uint16_t)ret << bit_index;
            }
            sw_spi_delay(priv);
        }

        if (ret != LISA_DEVICE_OK) {
            return ret;
        }
    }

    if (rx_frame) {
        *rx_frame = received;
    }
    return LISA_DEVICE_OK;
}

/**
 * @brief 开始一次软件 SPI transaction
 *
 * @param priv 软件 SPI 私有运行状态
 * @return LISA_DEVICE_OK transaction 启动成功
 * @return LISA_DEVICE_ERR_IO 驱动管理的 CS 设置失败
 */
static int sw_spi_transaction_begin(lisa_spi_sw_priv_t *priv)
{
    int ret = LISA_DEVICE_OK;
    if (priv->current_config.flags == LISA_SPI_FLAG_HARDWARE_CS) {
        ret = sw_spi_pin_write(&priv->io.cs, LISA_GPIO_LOW);
    }
    if (ret == LISA_DEVICE_OK) {
        /* 保证 CS 或空闲时钟到第一个 leading edge 之间有建立时间 */
        sw_spi_delay(priv);
    }
    return ret;
}

/**
 * @brief 结束一次软件 SPI transaction
 *
 * @param priv 软件 SPI 私有运行状态
 * @param transfer_ret 数据传输结果
 * @return LISA_DEVICE_OK transaction 结束成功
 * @return transfer_ret 数据传输错误
 * @return LISA_DEVICE_ERR_IO 时钟恢复或驱动管理的 CS 释放失败
 */
static int sw_spi_transaction_end(lisa_spi_sw_priv_t *priv, int transfer_ret)
{
    const bool cpol = priv->current_config.mode == LISA_SPI_MODE_2 || priv->current_config.mode == LISA_SPI_MODE_3;
    int clock_ret = sw_spi_pin_write(&priv->io.sclk, cpol ? LISA_GPIO_HIGH : LISA_GPIO_LOW);
    int cs_ret = LISA_DEVICE_OK;

    /* 保证最后一个采样边沿之后至少保留半个时钟周期再结束 transaction */
    sw_spi_delay(priv);
    if (priv->current_config.flags == LISA_SPI_FLAG_HARDWARE_CS) {
        cs_ret = sw_spi_pin_write(&priv->io.cs, LISA_GPIO_HIGH);
    }
    if (transfer_ret != LISA_DEVICE_OK) {
        return transfer_ret;
    }
    return clock_ret != LISA_DEVICE_OK ? clock_ret : cs_ret;
}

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
int lisa_spi_sw_configure_io(lisa_device_t *dev, const lisa_spi_sw_io_config_t *config)
{
    if (!lisa_device_is_initialized(dev) || !config || dev->api != &sw_spi_api) {
        return LISA_DEVICE_ERR_INVALID;
    }
    if (!sw_spi_pin_ready(&config->sclk) || !sw_spi_pin_ready(&config->mosi)) {
        return LISA_DEVICE_ERR_NOT_READY;
    }
    if ((config->miso.gpio_dev && !lisa_device_ready(config->miso.gpio_dev)) ||
        (config->cs.gpio_dev && !lisa_device_ready(config->cs.gpio_dev))) {
        return LISA_DEVICE_ERR_NOT_READY;
    }
    /* 标准 4-wire SPI 的所有有效信号必须使用不同引脚 */
    if (sw_spi_same_pin(&config->sclk, &config->mosi) || sw_spi_same_pin(&config->sclk, &config->miso) ||
        sw_spi_same_pin(&config->sclk, &config->cs) || sw_spi_same_pin(&config->mosi, &config->miso) ||
        sw_spi_same_pin(&config->mosi, &config->cs) || sw_spi_same_pin(&config->miso, &config->cs)) {
        return LISA_DEVICE_ERR_INVALID;
    }

    lisa_spi_sw_priv_t *priv = (lisa_spi_sw_priv_t *)dev->priv_data;
    /* IO 重配置与传输互斥，失败时保持设备不可传输状态 */
    lisa_mutex_lock(priv->transfer_mutex, LISA_OS_WAIT_FOREVER);
    priv->io_configured = false;
    priv->configured = false;

    int ret = lisa_gpio_configure(config->sclk.gpio_dev, config->sclk.pin, LISA_GPIO_CONFIG_OUTPUT_LOW);
    if (ret == LISA_DEVICE_OK) {
        ret = lisa_gpio_configure(config->mosi.gpio_dev, config->mosi.pin, LISA_GPIO_CONFIG_OUTPUT_LOW);
    }
    if (ret == LISA_DEVICE_OK && config->miso.gpio_dev) {
        ret = lisa_gpio_configure(config->miso.gpio_dev, config->miso.pin, LISA_GPIO_CONFIG_DEFAULT);
    }
    if (ret == LISA_DEVICE_OK && config->cs.gpio_dev) {
        ret = lisa_gpio_configure(config->cs.gpio_dev, config->cs.pin, LISA_GPIO_CONFIG_OUTPUT_HIGH);
    }
    if (ret == LISA_DEVICE_OK) {
        memcpy(&priv->io, config, sizeof(priv->io));
        priv->io_configured = true;
        priv->configured = false;
    }

    lisa_mutex_unlock(priv->transfer_mutex);
    return ret;
}

/**
 * @brief 配置软件 SPI 总线参数
 *
 * @param dev 软件 SPI 设备
 * @param config SPI 总线配置
 * @return LISA_DEVICE_OK 配置成功
 * @return LISA_DEVICE_ERR_INVALID 参数或配置值无效
 * @return LISA_DEVICE_ERR_NOT_READY 软件 SPI IO 尚未就绪
 * @return LISA_DEVICE_ERR_NOT_SUPPORT 请求了不支持的模式
 * @return 其他 GPIO 配置错误
 */
static int sw_spi_configure(lisa_device_t *dev, const lisa_spi_config_t *config)
{
    if (!lisa_device_is_initialized(dev) || !config) {
        return LISA_DEVICE_ERR_INVALID;
    }
    if (!config->master_mode || config->data_bits < 8U || config->data_bits > 9U) {
        return LISA_DEVICE_ERR_NOT_SUPPORT;
    }
    if (config->tx_transfer_mode != LISA_SPI_SOFTWARE_TRANSFER ||
        config->rx_transfer_mode != LISA_SPI_SOFTWARE_TRANSFER) {
        return LISA_DEVICE_ERR_NOT_SUPPORT;
    }
    if (config->flags != LISA_SPI_FLAG_SOFTWARE_CS && config->flags != LISA_SPI_FLAG_HARDWARE_CS) {
        return LISA_DEVICE_ERR_INVALID;
    }
    if (config->mode > LISA_SPI_MODE_3 || config->bit_order > LISA_SPI_BIT_ORDER_LSB_FIRST || config->frequency == 0U ||
        config->frequency > 500000U) {
        return LISA_DEVICE_ERR_INVALID;
    }

    lisa_spi_sw_priv_t *priv = (lisa_spi_sw_priv_t *)dev->priv_data;
    if (!priv) {
        return LISA_DEVICE_ERR_INVALID;
    }

    /* 半周期向上取整，保证生成的 SPI 时钟不高于请求频率 */
    const uint32_t period_divisor = config->frequency * 2U;
    uint32_t half_period_us = (1000000U + period_divisor - 1U) / period_divisor;
    if (half_period_us == 0U) {
        return LISA_DEVICE_ERR_INVALID;
    }

    lisa_mutex_lock(priv->transfer_mutex, LISA_OS_WAIT_FOREVER);
    priv->configured = false;
    if (!priv->io_configured || !sw_spi_pin_ready(&priv->io.sclk) || !sw_spi_pin_ready(&priv->io.mosi)) {
        lisa_mutex_unlock(priv->transfer_mutex);
        return LISA_DEVICE_ERR_NOT_READY;
    }
    if (config->flags == LISA_SPI_FLAG_HARDWARE_CS && !sw_spi_pin_ready(&priv->io.cs)) {
        lisa_mutex_unlock(priv->transfer_mutex);
        return LISA_DEVICE_ERR_INVALID;
    }

    const bool cpol = config->mode == LISA_SPI_MODE_2 || config->mode == LISA_SPI_MODE_3;
    int ret = lisa_gpio_configure(priv->io.sclk.gpio_dev, priv->io.sclk.pin,
                                  cpol ? LISA_GPIO_CONFIG_OUTPUT_HIGH : LISA_GPIO_CONFIG_OUTPUT_LOW);
    if (ret == LISA_DEVICE_OK) {
        ret = lisa_gpio_configure(priv->io.mosi.gpio_dev, priv->io.mosi.pin, LISA_GPIO_CONFIG_OUTPUT_LOW);
    }
    if (ret == LISA_DEVICE_OK && priv->io.miso.gpio_dev) {
        ret = lisa_gpio_configure(priv->io.miso.gpio_dev, priv->io.miso.pin, LISA_GPIO_CONFIG_DEFAULT);
    }
    if (ret == LISA_DEVICE_OK && config->flags == LISA_SPI_FLAG_HARDWARE_CS) {
        ret = lisa_gpio_configure(priv->io.cs.gpio_dev, priv->io.cs.pin, LISA_GPIO_CONFIG_OUTPUT_HIGH);
    }
    if (ret == LISA_DEVICE_OK) {
        memcpy(&priv->current_config, config, sizeof(*config));
        priv->half_period_us = half_period_us;
        priv->configured = true;
    }

    lisa_mutex_unlock(priv->transfer_mutex);
    return ret;
}

/**
 * @brief 获取软件 SPI 当前总线配置
 *
 * @param dev 软件 SPI 设备
 * @param config 当前配置输出地址
 * @return LISA_DEVICE_OK 获取成功
 * @return LISA_DEVICE_ERR_INVALID 参数无效
 * @return LISA_DEVICE_ERR_NOT_READY 软件 SPI 尚未完成配置
 */
static int sw_spi_get_config(lisa_device_t *dev, lisa_spi_config_t *config)
{
    if (!lisa_device_is_initialized(dev) || !config) {
        return LISA_DEVICE_ERR_INVALID;
    }

    lisa_spi_sw_priv_t *priv = (lisa_spi_sw_priv_t *)dev->priv_data;
    if (!priv) {
        return LISA_DEVICE_ERR_INVALID;
    }

    lisa_mutex_lock(priv->transfer_mutex, LISA_OS_WAIT_FOREVER);
    if (!priv->configured) {
        lisa_mutex_unlock(priv->transfer_mutex);
        return LISA_DEVICE_ERR_NOT_READY;
    }
    memcpy(config, &priv->current_config, sizeof(*config));
    lisa_mutex_unlock(priv->transfer_mutex);
    return LISA_DEVICE_OK;
}

/**
 * @brief 同步写入多个 SPI 数据帧
 *
 * @param dev 软件 SPI 设备
 * @param buf 发送缓冲区
 * @param len 数据帧数量
 * @return LISA_DEVICE_OK 写入成功
 * @return LISA_DEVICE_ERR_INVALID 参数无效
 * @return LISA_DEVICE_ERR_NOT_READY 软件 SPI 尚未完成配置
 * @return LISA_DEVICE_ERR_IO GPIO 操作失败
 */
static int sw_spi_write(lisa_device_t *dev, const uint8_t *buf, uint32_t len)
{
    if (!lisa_device_is_initialized(dev) || !buf || len == 0U) {
        return LISA_DEVICE_ERR_INVALID;
    }

    lisa_spi_sw_priv_t *priv = (lisa_spi_sw_priv_t *)dev->priv_data;
    if (!priv) {
        return LISA_DEVICE_ERR_INVALID;
    }

    lisa_mutex_lock(priv->transfer_mutex, LISA_OS_WAIT_FOREVER);
    if (!priv->configured) {
        lisa_mutex_unlock(priv->transfer_mutex);
        return LISA_DEVICE_ERR_NOT_READY;
    }
    int ret = sw_spi_transaction_begin(priv);
    for (uint32_t i = 0; ret == LISA_DEVICE_OK && i < len; i++) {
        ret = sw_spi_exchange_frame(priv, sw_spi_load_frame(buf, i, priv->current_config.data_bits), NULL);
    }
    ret = sw_spi_transaction_end(priv, ret);
    lisa_mutex_unlock(priv->transfer_mutex);
    return ret;
}

/**
 * @brief 同步读取多个 SPI 数据帧
 *
 * @param dev 软件 SPI 设备
 * @param buf 接收缓冲区
 * @param len 数据帧数量
 * @return LISA_DEVICE_OK 读取成功
 * @return LISA_DEVICE_ERR_INVALID 参数无效
 * @return LISA_DEVICE_ERR_NOT_READY 软件 SPI 尚未完成配置
 * @return LISA_DEVICE_ERR_NOT_SUPPORT 未配置 MISO
 * @return LISA_DEVICE_ERR_IO GPIO 操作失败
 */
static int sw_spi_read(lisa_device_t *dev, uint8_t *buf, uint32_t len)
{
    if (!lisa_device_is_initialized(dev) || !buf || len == 0U) {
        return LISA_DEVICE_ERR_INVALID;
    }

    lisa_spi_sw_priv_t *priv = (lisa_spi_sw_priv_t *)dev->priv_data;
    if (!priv) {
        return LISA_DEVICE_ERR_INVALID;
    }

    lisa_mutex_lock(priv->transfer_mutex, LISA_OS_WAIT_FOREVER);
    if (!priv->configured) {
        lisa_mutex_unlock(priv->transfer_mutex);
        return LISA_DEVICE_ERR_NOT_READY;
    }
    if (!sw_spi_pin_ready(&priv->io.miso)) {
        lisa_mutex_unlock(priv->transfer_mutex);
        return LISA_DEVICE_ERR_NOT_SUPPORT;
    }

    /* 读取期间持续发送全 1 dummy frame 以产生接收时钟 */
    const uint16_t dummy = priv->current_config.data_bits == 8U ? 0x00FFU : 0x01FFU;
    int ret = sw_spi_transaction_begin(priv);
    for (uint32_t i = 0; ret == LISA_DEVICE_OK && i < len; i++) {
        uint16_t received = 0U;
        ret = sw_spi_exchange_frame(priv, dummy, &received);
        if (ret == LISA_DEVICE_OK) {
            sw_spi_store_frame(buf, i, priv->current_config.data_bits, received);
        }
    }
    ret = sw_spi_transaction_end(priv, ret);
    lisa_mutex_unlock(priv->transfer_mutex);
    return ret;
}

/**
 * @brief 同步执行全双工 SPI 数据帧交换
 *
 * @param dev 软件 SPI 设备
 * @param xfer 全双工传输描述
 * @return LISA_DEVICE_OK 传输成功
 * @return LISA_DEVICE_ERR_INVALID 参数无效
 * @return LISA_DEVICE_ERR_NOT_READY 软件 SPI 尚未完成配置
 * @return LISA_DEVICE_ERR_NOT_SUPPORT 未配置 MISO
 * @return LISA_DEVICE_ERR_IO GPIO 操作失败
 */
static int sw_spi_transfer(lisa_device_t *dev, const lisa_spi_transfer_t *xfer)
{
    if (!lisa_device_is_initialized(dev) || !xfer || !xfer->tx_buf || !xfer->rx_buf || xfer->len == 0U) {
        return LISA_DEVICE_ERR_INVALID;
    }

    lisa_spi_sw_priv_t *priv = (lisa_spi_sw_priv_t *)dev->priv_data;
    if (!priv) {
        return LISA_DEVICE_ERR_INVALID;
    }

    lisa_mutex_lock(priv->transfer_mutex, LISA_OS_WAIT_FOREVER);
    if (!priv->configured) {
        lisa_mutex_unlock(priv->transfer_mutex);
        return LISA_DEVICE_ERR_NOT_READY;
    }
    if (!sw_spi_pin_ready(&priv->io.miso)) {
        lisa_mutex_unlock(priv->transfer_mutex);
        return LISA_DEVICE_ERR_NOT_SUPPORT;
    }

    int ret = sw_spi_transaction_begin(priv);
    for (uint32_t i = 0; ret == LISA_DEVICE_OK && i < xfer->len; i++) {
        uint16_t received = 0U;
        uint16_t outgoing = sw_spi_load_frame(xfer->tx_buf, i, priv->current_config.data_bits);
        ret = sw_spi_exchange_frame(priv, outgoing, &received);
        if (ret == LISA_DEVICE_OK) {
            sw_spi_store_frame(xfer->rx_buf, i, priv->current_config.data_bits, received);
        }
    }
    ret = sw_spi_transaction_end(priv, ret);
    lisa_mutex_unlock(priv->transfer_mutex);
    return ret;
}

/**
 * @brief 注册软件 SPI 传输回调
 *
 * @param dev 软件 SPI 设备
 * @param callback 传输完成回调
 * @param user_data 用户数据
 * @return LISA_DEVICE_ERR_NOT_SUPPORT 软件 SPI 仅支持同步 polling 传输
 */
static int sw_spi_register_callback(lisa_device_t *dev, lisa_spi_transfer_callback_t callback, void *user_data)
{
    (void)dev;
    (void)callback;
    (void)user_data;
    return LISA_DEVICE_ERR_NOT_SUPPORT;
}

/** 软件 SPI 设备 API 实现 */
static const lisa_spi_api_t sw_spi_api = {
    .configure = sw_spi_configure,
    .get_config = sw_spi_get_config,
    .transfer = sw_spi_transfer,
    .write = sw_spi_write,
    .read = sw_spi_read,
    .register_callback = sw_spi_register_callback,
};

/**
 * @brief 初始化 spi_sw0 软件设备
 *
 * @return LISA_DEVICE_OK 初始化成功
 * @return LISA_DEVICE_ERR_NO_MEM 互斥锁创建失败
 */
static int sw_spi0_init(void)
{
    memset(&spi_sw0_priv, 0, sizeof(spi_sw0_priv));
    spi_sw0_priv.transfer_mutex = lisa_mutex_create();
    return spi_sw0_priv.transfer_mutex ? LISA_DEVICE_OK : LISA_DEVICE_ERR_NO_MEM;
}

/**
 * @brief 反初始化 spi_sw0 软件设备
 *
 * @return LISA_DEVICE_OK 反初始化成功
 *
 * @note 调用方必须保证无传输在途且无并发业务使用该设备
 */
static int sw_spi0_deinit(void)
{
    if (spi_sw0_priv.transfer_mutex) {
        lisa_mutex_delete(spi_sw0_priv.transfer_mutex);
    }
    memset(&spi_sw0_priv, 0, sizeof(spi_sw0_priv));
    return LISA_DEVICE_OK;
}

/** 注册 spi_sw0 软件 SPI 设备 */
// clang-format off
LISA_DEVICE_REGISTER_DEINIT(spi_sw0, &sw_spi_api, &spi_sw0_priv, NULL, sw_spi0_init, sw_spi0_deinit,
                            LISA_DEVICE_LEVEL_NORMAL, LISA_DEVICE_PRIORITY_LOW);
// clang-format on
