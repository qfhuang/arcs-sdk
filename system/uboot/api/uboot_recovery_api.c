#include "uboot_recovery_api.h"

#include "../src/boot_config.h"
#include "../src/boot_control_store.h"
#include "boot_info_store.h"

static int uboot_recovery_request_soft(void)
{
    struct boot_info info;
    boot_info_store_get(&info);
    info.recover_reason = RECOVER_REASON_SOFT_REQ;
    boot_info_store_put(&info);
    boot_recovery_software_enter();
    /* FLASH backend: stage the recovery flags before any caller-issued
     * reset. AON backend turns this into a no-op. */
    (void)boot_info_store_flush();
    return 0;
}

int uboot_recovery_request(uboot_recovery_mode_t mode)
{
    switch (mode) {
    case UBOOT_RECOVERY_MODE_SOFT:
        return uboot_recovery_request_soft();
    case UBOOT_RECOVERY_MODE_HARD:
        return boot_control_store_set_recovery(true);
    default:
        return -1;
    }
}
