/*
 * Copyright (c) 2025, LISTENAI
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdint.h>
#include <stdio.h>

#include "Driver_AON_WDT.h"
#include "Driver_WDT.h"
#include "FreeRTOS.h"
#include "arcs_ap.h"
#include "sys/reboot.h"
#include "sys/reset_reason.h"
#include "task.h"

#define WDT_WRITE_MAGIC 0x5aa5u

static const char *core_name(void)
{
#if CONFIG_ARCS_AP_CORE
    return "ap";
#else
    return "cp";
#endif
}

static const char *case_name(void)
{
#if CONFIG_SYS_RESET_REASON_TEST_AP_WDT
    return "ap_wdt";
#elif CONFIG_SYS_RESET_REASON_TEST_CP_WDT
    return "cp_wdt";
#elif CONFIG_SYS_RESET_REASON_TEST_AON_WDT
    return "aon_wdt";
#elif CONFIG_SYS_RESET_REASON_TEST_REBOOT_HARD
    return "reboot_hard";
#elif CONFIG_SYS_RESET_REASON_TEST_REBOOT_SOFT
    return "reboot_soft";
#else
#error "A sys_reset_reason board test case must be selected"
#endif
}

static sys_reset_reason_t expected_reason(void)
{
#if CONFIG_SYS_RESET_REASON_TEST_AP_WDT
    /* The hardware bit cannot distinguish AP WDT from AP subsystem reset. */
    return SYS_RESET_REASON_WATCHDOG
           | SYS_RESET_REASON_SOFTWARE
           | SYS_RESET_REASON_AP_WDT_OR_AP_SUBSYS_RESET;
#elif CONFIG_SYS_RESET_REASON_TEST_CP_WDT
    return SYS_RESET_REASON_WATCHDOG | SYS_RESET_REASON_CP_WDT;
#elif CONFIG_SYS_RESET_REASON_TEST_AON_WDT
    return SYS_RESET_REASON_WATCHDOG | SYS_RESET_REASON_AON_WDT;
#elif CONFIG_SYS_RESET_REASON_TEST_REBOOT_HARD
    return SYS_RESET_REASON_SOFTWARE | SYS_RESET_REASON_AON_SW_RESET;
#else
    return SYS_RESET_REASON_SOFTWARE;
#endif
}

static void start_watchdog(WDT_RegDef *wdt)
{
    uint32_t ctrl = 0;

    ctrl = __RV_INSERT_FIELD(ctrl, WDT_CTRL_CLKSEL_Msk,
                             hal_driver_wdt_clk_src_32k);
    ctrl = __RV_INSERT_FIELD(ctrl, WDT_CTRL_INTTIME_Msk,
                             hal_driver_wdt_int_time_15);
    ctrl = __RV_INSERT_FIELD(ctrl, WDT_CTRL_RSTTIME_Msk,
                             hal_driver_wdt_rst_time_14);
    ctrl |= WDT_CTRL_RSTEN_Msk | WDT_CTRL_EN_Msk;

    wdt->REG_WREN.all = WDT_WRITE_MAGIC;
    wdt->REG_CTRL.all = ctrl;
}

static void trigger_reset(void)
{
#if CONFIG_SYS_RESET_REASON_TEST_AP_WDT
    /* AP WDT is accessible from CP. Route its timeout through APSOC so the
     * complete application restarts and CP can inspect PMU_RST_AP_SW_WDT. */
    IP_SYSCTRL->REG_SW_RESET_CP1.bit.AP2SOC_RST_CMN_EN = 1;
    IP_AP_CFG->REG_SW_RESET.bit.APWDT2APSOC_RST_EN = 1;
    start_watchdog(IP_AP_WDT);
#elif CONFIG_SYS_RESET_REASON_TEST_CP_WDT
    IP_SYSCTRL->REG_SW_RESET_CP1.bit.CMNWDT2CMN_RST_EN = 1;
    IP_SYSCTRL->REG_SW_RESET_CP1.bit.CMNWDT2CP_RST_EN = 1;
    IP_SYSCTRL->REG_SW_RESET_CP1.bit.CMNWDT2AP_RST_EN = 1;
    start_watchdog(IP_CP_WDT);
#elif CONFIG_SYS_RESET_REASON_TEST_AON_WDT
    void *aon_wdt = AON_WDT();

    AON_WDT_Initialize(aon_wdt, NULL, NULL);
    AON_WDT_PowerControl(aon_wdt, CSK_POWER_FULL);
    AON_WDT_Control(aon_wdt, HAL_AON_WDT_TIME_CFG, 32000u);
    AON_WDT_Control(aon_wdt,
                    HAL_AON_WDT_CTRL_RESET_MODE
                    | HAL_AON_WDT_RST_CORE_DOMAIN,
                    1u);
    AON_WDT_Enable(aon_wdt);
#elif CONFIG_SYS_RESET_REASON_TEST_REBOOT_HARD
    sys_reboot(SYS_REBOOT_HARD);
#else
    sys_reboot(SYS_REBOOT_SOFT);
#endif
}

int main(void)
{
    const sys_reset_reason_t actual = sys_reset_reason_get();
    const sys_reset_reason_t expected = expected_reason();
    const sys_reset_reason_t initial =
        SYS_RESET_REASON_POR | SYS_RESET_REASON_PIN;

    if (actual == expected) {
        printf("SYS_RESET_REASON_TEST PASS core=%s case=%s actual=0x%08lx expected=0x%08lx\n",
               core_name(), case_name(), (unsigned long)actual, (unsigned long)expected);
    } else if (actual == initial) {
        printf("SYS_RESET_REASON_TEST TRIGGER core=%s case=%s initial=0x%08lx\n",
               core_name(), case_name(), (unsigned long)actual);

        /* Ensure the trigger line reaches UART before the reset source fires. */
        vTaskDelay(pdMS_TO_TICKS(100));
        trigger_reset();
    } else {
        printf("SYS_RESET_REASON_TEST FAIL core=%s case=%s actual=0x%08lx expected=0x%08lx\n",
               core_name(), case_name(), (unsigned long)actual, (unsigned long)expected);
    }

    while (1) {
        vTaskDelay(portMAX_DELAY);
    }
}
