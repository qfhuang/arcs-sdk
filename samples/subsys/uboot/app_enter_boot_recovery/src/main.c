#include <stdio.h>

#include "FreeRTOS.h"
#include "sys/reboot.h"
#include "task.h"
#include "uboot_recovery_api.h"

#define RECOVERY_LOG_DRAIN_DELAY_MS 200U

/*
 * Default: SOFT recovery (transient AON request bit, cleared on next boot).
 * Build with -DSAMPLE_RECOVERY_MODE_HARD=1 to exercise the persistent HARD
 * path (writes flash store; survives software reboot until explicitly cleared).
 */
#ifndef SAMPLE_RECOVERY_MODE_HARD
#define SAMPLE_RECOVERY_MODE_HARD 0
#endif

#if SAMPLE_RECOVERY_MODE_HARD
#define SAMPLE_RECOVERY_MODE      UBOOT_RECOVERY_MODE_HARD
#define SAMPLE_RECOVERY_MODE_NAME "HARD"
#else
#define SAMPLE_RECOVERY_MODE      UBOOT_RECOVERY_MODE_SOFT
#define SAMPLE_RECOVERY_MODE_NAME "SOFT"
#endif

static void flush_recovery_log(void)
{
    /* Give the UART log path time to drain before the software reset fires. */
    fflush(stdout);
    vTaskDelay(pdMS_TO_TICKS(RECOVERY_LOG_DRAIN_DELAY_MS));
}

int main(void)
{
    printf("APP enter boot recovery sample running (" SAMPLE_RECOVERY_MODE_NAME " mode)\n");
    flush_recovery_log();

    if (uboot_recovery_request(SAMPLE_RECOVERY_MODE) != 0) {
        printf("APP request boot recovery mode failed\n");
        return -1;
    }

    printf("APP requested " SAMPLE_RECOVERY_MODE_NAME " boot recovery mode, rebooting\n");
    flush_recovery_log();
    sys_reboot(SYS_REBOOT_SOFT);
}
