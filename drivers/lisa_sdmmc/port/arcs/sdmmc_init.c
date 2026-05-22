/*
 * Copyright (c) 2025, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include "lib_sdc.h"
#include "drv_sdc.h"
#if defined(CONFIG_BOOT_ADB)
#include <ftsdc021.h>
#include "ClockManager.h"
#endif
#include "arcs_ap.h"
#include "FreeRTOS.h"

#include "sdmmc_init.h"

#define LOG_TAG "sdmmc_init"
#include <lisa_log.h>

#define SD_PORT SD_0

/* 默认扫描超时时间 */
#ifndef CONFIG_LISA_SDMMC_SCAN_TIMEOUT_MS
#if defined(CONFIG_BOOT_ADB)
#define CONFIG_LISA_SDMMC_SCAN_TIMEOUT_MS 1000
#else
#define CONFIG_LISA_SDMMC_SCAN_TIMEOUT_MS 3000
#endif
#endif

static SDCardInfo sd_info;

#define _DMA32  __attribute__((aligned(32)))
static _DMA32 uint8_t sd_adma_buf[512];

/**
 * @brief 配置 SDMMC 时钟和电源
 */
static void sdmmc_clock_power_init(void)
{
#if defined(CONFIG_BOOT_ADB)
    /* Match the SDIO host with the 2x flash clock path used by low-level demos. */
    HAL_CRM_SetSdio_hClkDiv(1U, 1U);
    HAL_CRM_SetSdio_hClkSrc(CRM_IpSrcFlashClk);
#endif

    /* Enable SDIO Host Clock */
    IP_AP_CFG->REG_CLK_CFG1.bit.ENA_SDIOH_CLK = 1;

    /* Release Reset signal */
    IP_SDIOH->REG_VR1.bit.LO_SD_RSTN = 1;

#if defined(CONFIG_BOOT_ADB)
    /* Match the boot recovery SD clock setup so card scan can switch modes. */
    IP_SDIOH->REG_CCR_TCR_SRR.bit.UPPER_BIT_SD_CLK_SEL = 0;
    IP_SDIOH->REG_CCR_TCR_SRR.bit.LOW_BIT_SD_CLK_SEL = 0;
#endif

    /* Enable SD Clock */
    IP_SDIOH->REG_CCR_TCR_SRR.bit.SD_CLK_EN = 1;

    /* Set SD power enable and voltage (3.3V) */
    IP_SDIOH->REG_HC1_PCR_BGCR.bit.SD_BUS_POW = 1;
    IP_SDIOH->REG_HC1_PCR_BGCR.bit.SD_BUS_VOL = 7;
}

/**
 * @brief 平台电源和时钟初始化（在设备注册时调用）
 *
 * @return 0 成功, -EIO 失败
 */
int sdmmc_platform_init(void)
{
    u32 option = SDC_OPTION_ENABLE | SDC_OPTION_SDIO_STD_FUNC;

#if !defined(CONFIG_BOOT_ADB)
    /* App-side SD/FS flows still rely on the legacy fixed-card sequence. */
    option |= SDC_OPTION_FIXED | SDC_OPTION_SDIO_FORCE_3_3_V;
#endif

    /* Platform init with clock/power callback */
    gm_api_sdc_platform_init(option, 0, sdmmc_clock_power_init, (u32)&sd_info);

#if !defined(CONFIG_BOOT_ADB)
    /* The app-side flow uses the legacy detection path and needs ADMA ready up front. */
    gm_sdc_api_action(SD_PORT, GM_SDC_ACTION_SET_ADMA_BUFER, sd_adma_buf, NULL);
#endif

    LISA_LOGI(LOG_TAG, "SDMMC platform initialized (clock and power configured)");
    return 0;
}

static const struct sdmmc_runtime_ops *g_sdmmc_runtime_ops;

void sdmmc_set_runtime_ops(const struct sdmmc_runtime_ops *ops)
{
    g_sdmmc_runtime_ops = ops;
}

/* 长循环 yield 派发：驱动不反向依赖任何 wdt 实现，由 caller 通过
 * runtime_ops->yield 注入；未注册即 no-op。 */
static void sdmmc_yield(void)
{
    if (g_sdmmc_runtime_ops != NULL && g_sdmmc_runtime_ops->yield != NULL) {
        g_sdmmc_runtime_ops->yield();
    }
}

#if defined(CONFIG_BOOT_ADB)
static uint32_t sdmmc_elapsed_ms(TickType_t start_ticks)
{
    return (uint32_t)pdTICKS_TO_MS(xTaskGetTickCount() - start_ticks);
}

static int sdmmc_card_exists(void)
{
    return (int)gm_sdc_api_action(SD_PORT, GM_SDC_ACTION_IS_CARD_EXIST, NULL, NULL);
}

/*
 * arcs_evb 没有把 SD 卡座的 CD# 引脚布到 SoC，PresentState.CARD_INSERT
 * 直接读会一直为 0，让上层误判"卡不在"。用 SDHCI 标准的软件 override 把
 * CD 信号源切到 CD_TEST_LV，并把 TEST_LV 设为 1，等价于"控制器侧永远看到
 * 卡在"——卡真不在的话，后续 CMD8/CMD0 自然 timeout 走错误返回，不依赖
 * 物理 CD 引脚。注意：必须在 IP 级复位与 SDHCI SOFT_RESET 之后调用，否则
 * 会被复位清掉。
 */
static void sdmmc_force_card_present(void)
{
    IP_SDIOH->REG_HC1_PCR_BGCR.bit.CD_TEST_LV = 1;
    IP_SDIOH->REG_HC1_PCR_BGCR.bit.CD_SEL = 1;
}

static int sdmmc_scan_card(uint32_t bus_speed)
{
    int ret = ERR_SD_CARD_NOT_EXIST;
    TickType_t start_ticks = xTaskGetTickCount();

    if (sdmmc_card_exists() != ERR_SD_NO_ERROR) {
        return ERR_SD_CARD_NOT_EXIST;
    }

    while (sdmmc_elapsed_ms(start_ticks) < CONFIG_LISA_SDMMC_SCAN_TIMEOUT_MS) {
        sdmmc_yield();
        ret = (int)gm_sdc_api_action(SD_PORT, GM_SDC_ACTION_CARD_SCAN, &bus_speed, NULL);
        if (ret == ERR_SD_NO_ERROR) {
            return 0;
        }
        if (ret == ERR_SD_CARD_NOT_EXIST) {
            return ret;
        }

        LISA_LOGW(LOG_TAG, "Card scan failed at speed=%u, ret=%d", (unsigned int)bus_speed, ret);
        if (sdmmc_elapsed_ms(start_ticks) >= CONFIG_LISA_SDMMC_SCAN_TIMEOUT_MS) {
            break;
        }
        sdmmc_yield();
        vTaskDelay(pdMS_TO_TICKS(100));
    }

    return ret;
}
#endif

/**
 * @brief 探测 SD/MMC 卡并配置（在 probe 时调用）
 *
 * @return 0 成功, -EIO 失败
 */
int sdmmc_hard_init(void)
{
    int ret;
    u32 bus_width = 4;

#if defined(CONFIG_BOOT_ADB)
    const uint32_t selected_speed = UHS_SDR25_BUS_SPEED;

    ret = (int)gm_sdc_api_action(SD_PORT, GM_SDC_ACTION_INIT, NULL, NULL);
    if (ret != ERR_SD_NO_ERROR) {
        LISA_LOGE(LOG_TAG, "SD host init failed: %d", ret);
        return -EIO;
    }

    ret = (int)gm_sdc_api_action(SD_PORT, GM_SDC_ACTION_SET_ADMA_BUFER, sd_adma_buf, NULL);
    if (ret != ERR_SD_NO_ERROR) {
        LISA_LOGE(LOG_TAG, "Set ADMA buffer failed: %d", ret);
        return -EIO;
    }

    ret = (int)gm_sdc_api_action(SD_PORT, GM_SDC_ACTION_SOFT_RESET, &(u32){SDHCI_SOFTRST_ALL}, NULL);
    if (ret != ERR_SD_NO_ERROR) {
        LISA_LOGE(LOG_TAG, "SD host soft reset failed: %d", ret);
        return -EIO;
    }

    /* 必须在上面两个复位之后调用，详见函数处注释。 */
    sdmmc_force_card_present();

    ret = sdmmc_scan_card(selected_speed);
    if (ret != 0) {
        if (ret == ERR_SD_CARD_NOT_EXIST) {
            LISA_LOGE(LOG_TAG, "SD card not present, last ret=%d", ret);
        } else {
            LISA_LOGE(LOG_TAG, "SD card scan timeout, last ret=%d", ret);
        }
        return -EIO;
    }
#else
    /* Keep the app-side flow on the proven card-detection sequence used by CI tests. */
    ret = (int)gm_sdc_api_action(SD_PORT, GM_SDC_ACTION_CARD_DETECTION, NULL, NULL);
    if (ret != 0) {
        LISA_LOGD(LOG_TAG, "Card detection failed: %d", ret);
        return -EIO;
    }

#endif

    ret = (int)gm_sdc_api_action(SD_PORT, GM_SDC_ACTION_SET_BUS_WIDTH, &bus_width, NULL);
#if defined(CONFIG_BOOT_ADB)
    if (ret != ERR_SD_NO_ERROR) {
        LISA_LOGE(LOG_TAG, "Set bus width failed: %d", ret);
        return -EIO;
    }
#else
    if (ret != 0) {
        LISA_LOGW(LOG_TAG, "Set bus width failed: %d", ret);
    }
#endif

    LISA_LOGI(LOG_TAG, "SD/MMC card detected and configured");
    return 0;
}
