/*
 * Copyright (c) 2025, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file main.c
 * @brief LISA ADC 基础读取示例
 *
 * 本示例演示如何使用 LISA ADC 驱动读取模拟信号：
 * 1. 初始化ADC设备
 * 2. 配置ADC通道参数（参考电压和分辨率）
 * 3. 循环读取ADC通道数值
 * 4. 转换为电压值并显示
 */
#define LOG_TAG "sample"
#include <lisa_log.h>

#include <stdbool.h>
#include <stdio.h>
#include "lisa_device.h"
#include "lisa_adc.h"
#include "IOMuxManager.h"

#ifdef CONFIG_BOARD_ARCS_EVB
#include "arcs_ap.h"
#elif defined(CONFIG_BOARD_VENUSA_RD_EVB)
#include "venusa_ap.h"
#endif

#include "FreeRTOS.h"
#include "task.h"

#ifdef CONFIG_BOARD_VENUSA_RD_EVB
#define ADC_CHANNEL        2
#define ADC_PIN            3       // GPIOB_03 -> Venusa Channel 2
#define ADC_REFERENCE      LISA_ADC_REF_VDD_IO_AUTO_MUL3
#define ADC_REFERENCE_MV   3300
#define ADC_REFERENCE_NAME "VDD_IO/3 with 3x buffer"
#else
#define ADC_CHANNEL        2
#define ADC_PIN            4       // GPIOB_04 -> Channel 2
#define ADC_REFERENCE      LISA_ADC_REF_VDD_3V6
#define ADC_REFERENCE_MV   3600
#define ADC_REFERENCE_NAME "3.6V"
#endif
#define ADC_DEVICE         "adc0"

/*
    为满足不同板型示例场景，重定向ADC设备的pinmux配置
*/
#ifdef CONFIG_BOARD_ARCS_EVB
void lisa_adc_pinmux()
{
    AON_IOMuxManager_PinConfigure(CSK_IOMUX_PAD_B, ADC_PIN, CSK_AON_IOMUX_FUNC_ALTER3);
    IP_AON_IOMUX->REG_PAD_AON_GPIOB_04.bit.PAD_AON_GPIOB_04_ANA_SEL = 0;
}
#elif defined(CONFIG_BOARD_VENUSA_RD_EVB)
void lisa_adc_pinmux()
{
    AON_IOMuxManager_PinConfigure(CSK_IOMUX_PAD_B, ADC_PIN, CSK_AON_IOMUX_FUNC_ALTER4);
    IP_AON_IOMUX->REG_PAD_AON_GPIOB_03.bit.PAD_AON_GPIOB_03_ANA_SEL = 0;
}
#endif


int main(int argc, char **argv)
{
    LISA_LOGI(LOG_TAG, "=== LISA ADC read example ===\n");

    /* 获取ADC设备 */
    lisa_device_t *adc_dev = lisa_device_get(ADC_DEVICE);
    if (!lisa_device_ready(adc_dev)) {
        LISA_LOGE(LOG_TAG, "Error: %s device not ready\n", ADC_DEVICE);
        return -1;
    }
    LISA_LOGI(LOG_TAG, "%s device ready\n", ADC_DEVICE);

    lisa_adc_capabilities_t capabilities;
    int ret = lisa_adc_get_capabilities(adc_dev, &capabilities);
    if (ret != LISA_DEVICE_OK) {
        LISA_LOGE(LOG_TAG, "Error: Failed to get ADC capabilities (code: %d)\n", ret);
        return -1;
    }
    if ((capabilities.reference_mask & LISA_ADC_REFERENCE_MASK(ADC_REFERENCE)) == 0) {
        LISA_LOGE(LOG_TAG, "Error: Reference %d is not supported\n", ADC_REFERENCE);
        return -1;
    }
    LISA_LOGI(LOG_TAG, "Capabilities: channels=0x%08lx, references=0x%08lx, default=%d\n",
              (unsigned long)capabilities.channel_mask,
              (unsigned long)capabilities.reference_mask,
              capabilities.default_reference);

    /* 配置当前平台支持的参考电压和10-bit分辨率 */
    lisa_adc_channel_config_t ch_config = {
        .reference = ADC_REFERENCE,
        .resolution = LISA_ADC_RESOLUTION_10BIT,
    };
    ret = lisa_adc_channel_setup(adc_dev, ADC_CHANNEL, &ch_config);
    if (ret != 0) {
        LISA_LOGE(LOG_TAG, "Error: Failed to configure channel %d (code: %d)\n", ADC_CHANNEL, ret);
        return -1;
    }
    LISA_LOGI(LOG_TAG, "Channel %d configured: %s reference, 10-bit resolution\n",
              ADC_CHANNEL, ADC_REFERENCE_NAME);

    LISA_LOGI(LOG_TAG, "Start reading ADC channel %d...\n\n", ADC_CHANNEL);

    while (1) {
        uint16_t raw_value = 0;
        ret = lisa_adc_read(adc_dev, ADC_CHANNEL, &raw_value);

        if (ret == 0) {
            /* 转换为电压值 (mV) */
            uint32_t voltage = LISA_ADC_RAW_TO_MV(raw_value, ADC_REFERENCE_MV, 10);
            LISA_LOGI(LOG_TAG, "Channel %d: raw=0x%04x (%4u), voltage=%4lu mV\n",
                   ADC_CHANNEL, raw_value, raw_value, voltage);
        } else {
            LISA_LOGE(LOG_TAG, "Error: ADC read failed (code: %d)\n", ret);
        }

        vTaskDelay(pdMS_TO_TICKS(1000));
    }

    return 0;
}
