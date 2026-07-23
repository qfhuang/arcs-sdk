/*
 * Copyright (c) 2025, LISTENAI
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdbool.h>
#include <stdio.h>

#include "sys/reset_reason.h"

uint32_t sys_arch_reset_reason_get(void);
void sys_arch_reset_reason_snapshot(void);

sys_reset_reason_t sys_reset_reason_get(void)
{
    return sys_arch_reset_reason_get();
}

/*
 * Idempotent guard：配置清硬件时 snapshot 是 destructive 操作；即使不清，
 * 也只保留启动早期的第一次快照，避免后续状态覆盖本次复位原因。
 */
void sys_reset_reason_snapshot(void)
{
    static bool done;

    if (done) {
        return;
    }
    sys_arch_reset_reason_snapshot();
    done = true;
}

void sys_reset_reason_banner(void)
{
    sys_reset_reason_t r = sys_reset_reason_get();

    printf("Reset reason: 0x%08lx", (unsigned long)r);
    if (r & SYS_RESET_REASON_POR)      printf(" POR");
    if (r & SYS_RESET_REASON_PIN)      printf(" PIN");
    if (r & SYS_RESET_REASON_WATCHDOG) printf(" WATCHDOG");
    if (r & SYS_RESET_REASON_SOFTWARE) printf(" SOFTWARE");
    if (r & SYS_RESET_REASON_AP_WDT_OR_AP_SUBSYS_RESET)
        printf(" AP_WDT_OR_AP_SUBSYS_RESET");
    if (r & SYS_RESET_REASON_CP_WDT)   printf(" CP_WDT");
    if (r & SYS_RESET_REASON_AON_WDT)  printf(" AON_WDT");
    if (r & SYS_RESET_REASON_AON_SW_RESET) printf(" AON_SW_RESET");
    if (r & SYS_RESET_REASON_UNKNOWN)  printf(" UNKNOWN");
    printf("\n");
}
