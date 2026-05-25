#ifndef __BOOT_CONFIG_H__
#define __BOOT_CONFIG_H__

#include <stdbool.h>

#include "stdint.h"
#include "stddef.h"

#define BOOT_PROTECT_AREA_SIZE (256 * 1024)

#ifndef CONFIG_MEM_FLASH_BASE
#define CONFIG_MEM_FLASH_BASE 0x30000000UL
#endif

#define APPLICATION_ADDRESS             CONFIG_APPLICATION_ADDRESS
#define APPLICATION_DYNAMIC_ADDRESS     CONFIG_APPLICATION_DYNAMIC_ADDRESS
#ifdef CONFIG_APPLICATION_ADDRESS
#define BOOT_DEFAULT_APP_ADDRESS        CONFIG_APPLICATION_ADDRESS
#else
#define BOOT_DEFAULT_APP_ADDRESS        (CONFIG_MEM_FLASH_BASE + CONFIG_BOOT_FLASH_SIZE)
#endif
#define BOOT_RECOVERY_REQUEST_MAX_COUNT 5

static inline uint32_t boot_default_app_addr_get(void)
{
    return BOOT_DEFAULT_APP_ADDRESS;
}

struct boot_info {
    uint32_t reboot_cnt: 8;
    uint32_t recover_reason: 8;
    uint32_t ota_pending: 1;    /* OTA handoff 待处理 */
    uint32_t shutdown_req: 1;   /* app 请求软关机 */
    uint32_t reserved: 11;
    uint32_t handshake_timeout: 1;
    uint32_t boot_wdt: 1;
    uint32_t req: 1;
};

enum {
    RECOVER_REASON_NONE = 0,
    RECOVER_REASON_SOFT_REQ,
    RECOVER_REASON_HARD_REQ,
    RECOVER_REASON_APP_INVALID,
    RECOVER_REASON_AP_WDT_TIMEOUT,
    RECOVER_REASON_BOOT_WDT_TIMEOUT,
    RECOVER_REASON_MAX,
};

#ifdef CONFIG_BOOT_VADDR_REMAP

/* Runtime partition descriptor stored in AON register */
struct boot_partition_info {
    uint32_t region   : 4;   /* vaddr_region_t: 0=A, 1=B, 2=C, 3=D */
    uint32_t target   : 4;   /* vaddr_target_t: 0=PSRAM, 1=Flash */
    uint32_t offset   : 20;  /* flash/psram offset >> 12 (4KB units, max 4GB) */
    uint32_t valid    : 4;   /* 0xA = valid marker */
};

#define BOOT_PARTITION_VALID_MARKER  0xA

#endif

/* AON-only: arms recovery for the next boot via the AON request bit. Not persisted. */
void boot_recovery_software_enter(void);

/*
 * Clear the persistent recovery flag in boot_control_store and reset the
 * transient AON markers (req / recover_reason / reboot_cnt) so the next boot
 * exits recovery and runs the application.
 *
 * Internal helper for boot/recovery shell commands; intentionally not exposed
 * via the public uboot_recovery_api header so app code cannot exit hard
 * recovery silently — the user must re-enter recovery shell to call this.
 */
int boot_recovery_clear(void);

#endif
