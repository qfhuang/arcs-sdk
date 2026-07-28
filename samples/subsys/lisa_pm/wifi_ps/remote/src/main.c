/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file main.c
 * @brief LISA PM 双核 WiFi PS 示例（AP 核）
 *
 * AP 在双核 PM 模式下作为运行中的对端核心：冷启动时拉起 CP，随后通过
 * lisa_pm 初始化 PM 框架。这里不使用单核 PM boot-shim 的
 * arcs_early_startup_hook()/ap_startup_dispatch()。
 */

#define LOG_TAG "lisa_pm_dc_ap"
#include <lisa_log.h>

#include <stdint.h>

#include "FreeRTOS.h"
#include "task.h"

#include "IOMuxManager.h"
#include "arcs_ap.h"
#include "ic_lock.h"
#include "ipc.h"
#include "ipc_shared.h"
#include "lisa_pm.h"
#include "memap.h"

#ifndef EXPECTED_CP_FLASH_BASE
#define EXPECTED_CP_FLASH_BASE     0x30100000U
#endif

#ifndef EXPECTED_AP_PSRAM_BASE
#define EXPECTED_AP_PSRAM_BASE     0x28000000U
#endif

#ifndef EXPECTED_AP_PSRAM_SIZE
#define EXPECTED_AP_PSRAM_SIZE     0x00400000U
#endif

_Static_assert(MEM_CP_FLASH_BASE == EXPECTED_CP_FLASH_BASE,
               "remote/memap.h MEM_CP_FLASH_BASE must match CP prj.conf");
_Static_assert(CONFIG_MEM_PSRAM_BASE == EXPECTED_AP_PSRAM_BASE,
               "AP PSRAM base must be 0x28000000");
_Static_assert(CONFIG_MEM_PSRAM_SIZE == EXPECTED_AP_PSRAM_SIZE,
               "AP PSRAM size must be 4M");

void lisa_uart1_pinmux(void)
{
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, 4, CSK_IOMUX_FUNC_ALTER3);
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, 5, CSK_IOMUX_FUNC_ALTER3);
}

static void boot_cp_from_flash(void)
{
    LOGI("boot cp from flash: 0x%08lx", (unsigned long)MEM_CP_FLASH_BASE);
    IP_CMN_SYS->REG_N300_CP_RST_ADDR.all = MEM_CP_FLASH_BASE;
    IP_SYSCTRL->REG_SW_RESET_CP0.all = 0xCAFE000A;
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    LOGI("=== LISA PM dual core WiFi PS AP ===");

    boot_cp_from_flash();

    if (lisa_pm_init() != 0) {
        LOGE("AP lisa_pm_init failed");
        return -1;
    }
    LOGI("AP lisa_pm init ok");

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(10000));
    }

    return 0;
}
