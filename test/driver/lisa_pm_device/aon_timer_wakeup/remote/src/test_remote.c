/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "FreeRTOS.h"
#include "task.h"
#include "arcs_ap.h"
#include "lisa_pm.h"
#include "memap.h"

#ifndef EXPECTED_CP_FLASH_BASE
#define EXPECTED_CP_FLASH_BASE 0x30100000U
#endif

#ifndef EXPECTED_AP_PSRAM_BASE
#define EXPECTED_AP_PSRAM_BASE 0x28000000U
#endif

#ifndef EXPECTED_AP_PSRAM_SIZE
#define EXPECTED_AP_PSRAM_SIZE 0x00400000U
#endif

_Static_assert(MEM_CP_FLASH_BASE == EXPECTED_CP_FLASH_BASE,
               "CP flash base must match the test image address");
_Static_assert(CONFIG_MEM_PSRAM_BASE == EXPECTED_AP_PSRAM_BASE,
               "AP PSRAM base must be 0x28000000");
_Static_assert(CONFIG_MEM_PSRAM_SIZE == EXPECTED_AP_PSRAM_SIZE,
               "AP PSRAM size must be 4M");

static void boot_cp(void)
{
    IP_CMN_SYS->REG_N300_CP_RST_ADDR.all = MEM_CP_FLASH_BASE;
    __asm__ volatile ("fence iorw,iorw" : : : "memory");
    IP_SYSCTRL->REG_SW_RESET_CP0.all = 0xCAFE000A;
}

int main(void)
{
    boot_cp();
    if (lisa_pm_init() != 0) {
        return -1;
    }

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(10000));
    }

    return 0;
}
