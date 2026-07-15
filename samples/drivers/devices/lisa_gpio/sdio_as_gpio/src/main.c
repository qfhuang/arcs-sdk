/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file main.c
 * @brief Venusa SDIO 引脚作为 GPIO 使用示例
 *
 * 使用跳线连接 SDIO_CLK 和 SDIO_CMD：
 * - SDIO_CLK 复用为 GPIOB 10，作为输出
 * - SDIO_CMD 复用为 GPIOB 11，作为输入并启用双边沿中断
 */

#define LOG_TAG "sdio_gpio" /** 日志标签 */
#include <lisa_log.h>

#include <stdint.h>
#include "lisa_device.h"
#include "lisa_gpio.h"
#include "IOMuxManager.h"

#include "FreeRTOS.h"
#include "task.h"

#if !defined(CONFIG_SOC_VENUSA)
#error "This sample only supports VENUSA"
#endif

#define GPIO_DEVICE        "gpiob" /** GPIOB 设备名称 */
#define SDIO_CLK_IOMUX_PIN 0U      /** SDIO_CLK 在 SDIO PAD 中的引脚编号 */
#define SDIO_CMD_IOMUX_PIN 1U      /** SDIO_CMD 在 SDIO PAD 中的引脚编号 */
#define SDIO_CLK_GPIOB_PIN 10U     /** SDIO_CLK 对应的 GPIOB 引脚编号 */
#define SDIO_CMD_GPIOB_PIN 11U     /** SDIO_CMD 对应的 GPIOB 引脚编号 */
#define SIGNAL_SETTLE_MS   20U     /** 输入信号稳定等待时间 */
#define TOGGLE_INTERVAL_MS 1000U   /** 输出电平翻转间隔 */

static volatile uint32_t s_irq_count; /** SDIO_CMD 累计中断次数 */

/**
 * @brief 配置示例使用的 SDIO 引脚为 GPIO 功能
 *
 * GPIOB 设备初始化时调用此函数，仅配置 SDIO_CLK 和 SDIO_CMD，
 * 不改变 SDIO_DAT0～DAT3 的复用状态
 */
void lisa_gpiob_pinmux(void)
{
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_SDIO, SDIO_CLK_IOMUX_PIN, CSK_IOMUX_FUNC_ALTER1);
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_SDIO, SDIO_CMD_IOMUX_PIN, CSK_IOMUX_FUNC_ALTER1);
}

/**
 * @brief SDIO_CMD GPIO 双边沿中断回调
 *
 * @param pin 触发中断的 GPIOB 引脚编号
 * @param user_data 用户数据，本示例未使用
 */
static void sdio_cmd_irq_callback(uint32_t pin, void *user_data)
{
    (void)user_data;

    if (pin == SDIO_CMD_GPIOB_PIN) {
        s_irq_count++;
    }
}

/**
 * @brief 示例程序入口
 *
 * @param argc 命令行参数数量，本示例未使用
 * @param argv 命令行参数列表，本示例未使用
 * @return 0 程序正常运行
 * @return -1 初始化或 GPIO 操作失败
 */
int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    LISA_LOGI(LOG_TAG, "=== VENUSA SDIO as GPIO example ===");
    LISA_LOGI(LOG_TAG, "Connect SDIO_CLK to SDIO_CMD");

    /** 获取 GPIOB 设备实例 */
    lisa_device_t *gpio_dev = lisa_device_get(GPIO_DEVICE);
    if (!lisa_device_ready(gpio_dev)) {
        LISA_LOGE(LOG_TAG, "Error: %s device not ready", GPIO_DEVICE);
        return -1;
    }
    LISA_LOGI(LOG_TAG, "%s device ready", GPIO_DEVICE);

    /** GPIO API 返回值 */
    int ret = lisa_gpio_configure(gpio_dev, SDIO_CLK_GPIOB_PIN, LISA_GPIO_CONFIG_OUTPUT_LOW);
    if (ret != 0) {
        LISA_LOGE(LOG_TAG, "Configure GPIOB %u as output failed: %d", SDIO_CLK_GPIOB_PIN, ret);
        return -1;
    }

    ret = lisa_gpio_configure(gpio_dev, SDIO_CMD_GPIOB_PIN, LISA_GPIO_CONFIG_INPUT_PULLDOWN);
    if (ret != 0) {
        LISA_LOGE(LOG_TAG, "Configure GPIOB %u as input failed: %d", SDIO_CMD_GPIOB_PIN, ret);
        return -1;
    }

    vTaskDelay(pdMS_TO_TICKS(SIGNAL_SETTLE_MS));

    ret = lisa_gpio_configure_irq(gpio_dev, SDIO_CMD_GPIOB_PIN, LISA_GPIO_IRQ_EDGE_BOTH, sdio_cmd_irq_callback, NULL);
    if (ret != 0) {
        LISA_LOGE(LOG_TAG, "Configure GPIOB %u interrupt failed: %d", SDIO_CMD_GPIOB_PIN, ret);
        return -1;
    }

    ret = lisa_gpio_enable_irq(gpio_dev, SDIO_CMD_GPIOB_PIN);
    if (ret != 0) {
        LISA_LOGE(LOG_TAG, "Enable GPIOB %u interrupt failed: %d", SDIO_CMD_GPIOB_PIN, ret);
        return -1;
    }

    uint32_t output_level = LISA_GPIO_LOW;    /** GPIOB 10 当前输出电平 */
    uint32_t handled_irq_count = s_irq_count; /** 主任务已处理的中断次数 */

    while (1) {
        output_level = output_level ? LISA_GPIO_LOW : LISA_GPIO_HIGH;
        ret = lisa_gpio_write_pin(gpio_dev, SDIO_CLK_GPIOB_PIN, output_level);
        if (ret != 0) {
            LISA_LOGE(LOG_TAG, "Write GPIOB %u failed: %d", SDIO_CLK_GPIOB_PIN, ret);
            vTaskDelay(pdMS_TO_TICKS(TOGGLE_INTERVAL_MS));
            continue;
        }

        LISA_LOGI(LOG_TAG, "GPIOB %u output: %s", SDIO_CLK_GPIOB_PIN, output_level == LISA_GPIO_HIGH ? "HIGH" : "LOW");
        vTaskDelay(pdMS_TO_TICKS(TOGGLE_INTERVAL_MS));

        uint32_t current_irq_count = s_irq_count; /** 当前累计中断次数 */
        if (current_irq_count != handled_irq_count) {
            /** GPIOB 11 当前输入电平 */
            int input_level = lisa_gpio_read_pin(gpio_dev, SDIO_CMD_GPIOB_PIN);
            if (input_level < 0) {
                LISA_LOGE(LOG_TAG, "Read GPIOB %u failed: %d", SDIO_CMD_GPIOB_PIN, input_level);
            } else {
                LISA_LOGI(LOG_TAG, "Interrupt triggered on GPIOB %u, count=%u, input=%s", SDIO_CMD_GPIOB_PIN,
                          current_irq_count, input_level == LISA_GPIO_HIGH ? "HIGH" : "LOW");
            }
            handled_irq_count = current_irq_count;
        } else {
            LISA_LOGI(LOG_TAG, "Waiting for interrupt...");
        }
    }

    return 0;
}
