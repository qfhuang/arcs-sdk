/*
 * Copyright (c) 2025, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file lisa_display_cmd_bus_sw_spi.c
 * @brief 基于 LISA SPI 的 3-wire/9-bit Display 命令总线
 *
 * 本驱动只负责 Display 命令协议适配：
 * - 通过独立 GPIO 管理 CS transaction
 * - 将 D/C 与 8-bit payload 编码为 9-bit SPI frame
 * - 将 SPI 时序交给配置的 lisa_spi 设备（通常为 spi_sw0）
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "lisa_device.h"
#include "lisa_display.h"
#include "lisa_display_bus.h"
#include "lisa_gpio.h"
#include "lisa_spi.h"

#define LOG_TAG "cmd_bus_sw_spi"
#include "lisa_log.h"

#define SW_SPI_ENCODE_CHUNK_FRAMES 16U /** 单次编码的最大 9-bit 数据帧数量 */

/* ========================================================================
 * 私有数据结构
 * ======================================================================== */
/**
 * @brief 软件 SPI 命令总线私有数据
 */
typedef struct {
    lisa_device_t *spi_dev; /** LISA SPI 设备 */
    lisa_device_t *cs_gpio; /** CS 所属 GPIO 设备 */
    uint32_t cs_pin;        /** CS 引脚编号 */
    uint8_t use_dc_bit;     /** 是否将 D/C 编码到 SPI 数据帧 */
    uint8_t cmd_dc_bit;     /** 命令帧的 D/C 位 */
    uint8_t data_dc_bit;    /** 数据帧的 D/C 位 */
    bool initialized;       /** 命令总线是否完成初始化 */
} sw_spi_cmd_bus_priv_t;

static sw_spi_cmd_bus_priv_t sw_spi_priv; /** 软件 SPI 命令总线全局实例 */

/* ========================================================================
 * 软件 SPI 时序实现
 * ======================================================================== */

/**
 * @brief 设置命令总线 CS 状态
 *
 * @param priv 命令总线私有数据
 * @param active true 表示选中设备，false 表示释放设备
 * @return LISA_DEVICE_OK 设置成功
 * @return 其他负值 GPIO 写入失败
 */
static int sw_spi_set_cs(sw_spi_cmd_bus_priv_t *priv, bool active)
{
    return lisa_gpio_write_pin(priv->cs_gpio, priv->cs_pin, active ? LISA_GPIO_LOW : LISA_GPIO_HIGH);
}

/**
 * @brief 发送 8-bit 命令及参数
 *
 * @param priv 命令总线私有数据
 * @param cmd 8-bit 命令
 * @param data 参数数据，可为 NULL
 * @param len 参数数据长度
 * @return LISA_DEVICE_OK 发送成功
 * @return 其他负值 SPI 发送失败
 */
static int sw_spi_write_8bit(sw_spi_cmd_bus_priv_t *priv, uint8_t cmd, const uint8_t *data, size_t len)
{
    int ret = lisa_spi_write(priv->spi_dev, &cmd, 1U);
    if (ret != LISA_DEVICE_OK || !data || len == 0U) {
        return ret;
    }

    return lisa_spi_write(priv->spi_dev, data, (uint32_t)len);
}

/**
 * @brief 发送 9-bit 命令及参数
 *
 * @param priv 命令总线私有数据
 * @param cmd 8-bit 命令
 * @param data 参数数据，可为 NULL
 * @param len 参数数据长度
 * @return LISA_DEVICE_OK 发送成功
 * @return 其他负值 SPI 发送失败
 */
static int sw_spi_write_9bit(sw_spi_cmd_bus_priv_t *priv, uint8_t cmd, const uint8_t *data, size_t len)
{
    /* bit 8 编码命令 D/C，低 8 位保存命令 */
    uint16_t command_frame = ((uint16_t)priv->cmd_dc_bit << 8) | cmd;
    int ret = lisa_spi_write(priv->spi_dev, (const uint8_t *)&command_frame, 1U);
    if (ret != LISA_DEVICE_OK) {
        return ret;
    }

    /* 分块编码参数，避免按参数总长度占用栈空间 */
    while (data && len > 0U) {
        uint16_t frames[SW_SPI_ENCODE_CHUNK_FRAMES]; /** 当前分块的 9-bit 数据帧 */
        size_t chunk = len > SW_SPI_ENCODE_CHUNK_FRAMES ? SW_SPI_ENCODE_CHUNK_FRAMES : len;

        for (size_t i = 0; i < chunk; i++) {
            frames[i] = ((uint16_t)priv->data_dc_bit << 8) | data[i];
        }

        ret = lisa_spi_write(priv->spi_dev, (const uint8_t *)frames, (uint32_t)chunk);
        if (ret != LISA_DEVICE_OK) {
            return ret;
        }
        data += chunk;
        len -= chunk;
    }

    return LISA_DEVICE_OK;
}

/* ========================================================================
 * lisa_display_cmd_bus_api_t 接口实现
 * ======================================================================== */

/**
 * @brief 配置软件 SPI 命令总线
 *
 * @param cmd_bus_type 命令总线类型
 * @param cmd_bus_config 命令总线配置
 * @return LISA_DEVICE_OK 配置成功
 * @return LISA_DEVICE_ERR_INVALID 参数或设备配置无效
 * @return 其他负值 GPIO 或 SPI 配置失败
 */
static int sw_spi_cmd_bus_configure(lisa_display_cmd_bus_type_t cmd_bus_type,
                                      const lisa_display_cmd_bus_config_u *cmd_bus_config)
{
    if (cmd_bus_type != LISA_DISPLAY_CMD_BUS_SW_SPI || !cmd_bus_config) {
        return LISA_DEVICE_ERR_INVALID;
    }

    sw_spi_cmd_bus_priv_t *priv = &sw_spi_priv;
    priv->initialized = false;

    const lisa_display_cmd_sw_spi_config_t *config = &cmd_bus_config->sw_spi;
    if (!lisa_device_ready(config->spi_dev) || !lisa_device_ready(config->io_config.sclk.gpio_dev) ||
        !lisa_device_ready(config->io_config.mosi.gpio_dev) || !lisa_device_ready(config->io_config.cs.gpio_dev) ||
        (config->io_config.miso.gpio_dev && !lisa_device_ready(config->io_config.miso.gpio_dev)) ||
        config->spi_mode > LISA_SPI_MODE_3) {
        LOGE("SPI command IO device not ready, or invalid SPI mode");
        return LISA_DEVICE_ERR_INVALID;
    }

    /* 将 Display IO 配置转换为通用软件 SPI IO 配置 */
    lisa_spi_sw_io_config_t spi_io = {
        .sclk = { .gpio_dev = config->io_config.sclk.gpio_dev, .pin = config->io_config.sclk.pin },
        .mosi = { .gpio_dev = config->io_config.mosi.gpio_dev, .pin = config->io_config.mosi.pin },
        .miso = { .gpio_dev = config->io_config.miso.gpio_dev, .pin = config->io_config.miso.pin },
        .cs = { .gpio_dev = config->io_config.cs.gpio_dev, .pin = config->io_config.cs.pin },
    };
    int ret = lisa_spi_sw_configure_io(config->spi_dev, &spi_io);
    if (ret != LISA_DEVICE_OK) {
        LOGE("Failed to configure software SPI IO: %d", ret);
        return ret;
    }

    priv->spi_dev = config->spi_dev;
    priv->cs_gpio = config->io_config.cs.gpio_dev;
    priv->cs_pin = config->io_config.cs.pin;
    priv->use_dc_bit = config->use_dc_bit;
    /* 根据面板协议确定命令帧和数据帧的 D/C 极性 */
    if (priv->use_dc_bit) {
        priv->data_dc_bit = config->dc_zero_on_data ? 0U : 1U;
        priv->cmd_dc_bit = config->dc_zero_on_data ? 1U : 0U;
    } else {
        priv->data_dc_bit = 0U;
        priv->cmd_dc_bit = 0U;
    }

    ret = lisa_gpio_configure(priv->cs_gpio, priv->cs_pin, LISA_GPIO_CONFIG_OUTPUT_HIGH);
    if (ret != LISA_DEVICE_OK) {
        LOGE("Failed to configure command CS pin: %d", ret);
        return ret;
    }

    /* CS 由命令总线统一管理，底层 SPI 仅负责连续输出数据帧 */
    lisa_spi_config_t spi_config = LISA_SPI_CONFIG_DEFAULT();
    spi_config.frequency = config->spi_freq ? config->spi_freq : 500000U;
    spi_config.mode = (lisa_spi_mode_t)config->spi_mode;
    spi_config.bit_order = config->lsb_first ? LISA_SPI_BIT_ORDER_LSB_FIRST : LISA_SPI_BIT_ORDER_MSB_FIRST;
    spi_config.data_bits = priv->use_dc_bit ? 9U : 8U;
    spi_config.flags = LISA_SPI_FLAG_SOFTWARE_CS;
    spi_config.master_mode = true;
    spi_config.tx_transfer_mode = LISA_SPI_SOFTWARE_TRANSFER;
    spi_config.rx_transfer_mode = LISA_SPI_SOFTWARE_TRANSFER;

    ret = lisa_spi_configure(priv->spi_dev, &spi_config);
    if (ret != LISA_DEVICE_OK) {
        LOGE("Failed to configure SPI command device: %d", ret);
        return ret;
    }

    priv->initialized = true;
    LOGI("SPI command bus configured: freq=%lu Hz, mode=%u, data_bits=%u",
         (unsigned long)spi_config.frequency, (unsigned int)spi_config.mode,
         (unsigned int)spi_config.data_bits);
    return LISA_DEVICE_OK;
}

/**
 * @brief 发送命令及参数数据
 *
 * @param cmd 命令值
 * @param cmd_bits 命令位宽，当前仅支持 8 bit
 * @param data 参数数据，可为 NULL
 * @param len 参数数据长度
 * @return LISA_DEVICE_OK 发送成功
 * @return LISA_DEVICE_ERR_NOT_READY 命令总线未初始化
 * @return LISA_DEVICE_ERR_INVALID 参数无效
 * @return 其他负值 CS 或 SPI 操作失败
 */
static int sw_spi_cmd_bus_write_cmd(uint32_t cmd, uint8_t cmd_bits,
                                      const void *data, size_t len)
{
    sw_spi_cmd_bus_priv_t *priv = &sw_spi_priv;

    if (!priv->initialized) {
        LOGE("Bus not initialized");
        return LISA_DEVICE_ERR_NOT_READY;
    }
    if (cmd_bits != 8U || (len > 0U && !data)) {
        return LISA_DEVICE_ERR_INVALID;
    }

    /* 命令和全部参数共用一次 CS transaction */
    int ret = sw_spi_set_cs(priv, true);
    if (ret != LISA_DEVICE_OK) {
        return ret;
    }

    if (priv->use_dc_bit) {
        ret = sw_spi_write_9bit(priv, (uint8_t)cmd, (const uint8_t *)data, len);
    } else {
        ret = sw_spi_write_8bit(priv, (uint8_t)cmd, (const uint8_t *)data, len);
    }

    /* 即使 SPI 发送失败也必须释放 CS，并优先返回发送错误 */
    int cs_ret = sw_spi_set_cs(priv, false);
    return ret != LISA_DEVICE_OK ? ret : cs_ret;
}

/**
 * @brief 读取面板命令数据
 *
 * @param cmd 命令值
 * @param cmd_bits 命令位宽
 * @param data 接收缓冲区
 * @param len 接收数据长度
 * @return LISA_DEVICE_ERR_NOT_SUPPORT 当前不支持读取
 */
static int sw_spi_cmd_bus_read_cmd(uint32_t cmd, uint8_t cmd_bits,
                                     void *data, size_t len)
{
    /* 软件 SPI 读取功能暂不实现 */
    LOGW("Software SPI read not implemented yet");
    return LISA_DEVICE_ERR_NOT_SUPPORT;
}

/* ========================================================================
 * API 结构体
 * ======================================================================== */

static const lisa_display_cmd_bus_api_t sw_spi_cmd_bus_api = {
    .configure = sw_spi_cmd_bus_configure,
    .write_cmd = sw_spi_cmd_bus_write_cmd,
    .read_cmd = sw_spi_cmd_bus_read_cmd,
};

/**
 * @brief 初始化软件 SPI 命令总线设备
 *
 * @return LISA_DEVICE_OK 初始化成功
 */
static int bus_sw_spi_init(void)
{
    memset(&sw_spi_priv, 0, sizeof(sw_spi_priv));

    return LISA_DEVICE_OK;
}

/** 注册软件 SPI 命令总线设备 */
LISA_DEVICE_REGISTER(cmd_bus_sw_spi, &sw_spi_cmd_bus_api, &sw_spi_priv, NULL, bus_sw_spi_init,
                     LISA_DEVICE_LEVEL_NORMAL, LISA_DEVICE_PRIORITY_HIGH);
