#include "boot_config.h"

#include "boot_control_store.h"
#include "boot_info_store.h"

void boot_recovery_software_enter(void)
{
    /* Set recovery request bit; consumed on next boot.
     * AON backend writes through to RSVD4 immediately; FLASH backend
     * stages in RAM cache — the reset trigger site must flush. */
    struct boot_info info;
    boot_info_store_get(&info);
    info.req = 1;
    boot_info_store_put(&info);
}

int boot_recovery_clear(void)
{
    int r = boot_control_store_set_recovery(false);
    if (r != 0) {
        return r;
    }

    struct boot_info info;
    boot_info_store_get(&info);
    info.req = 0;
    info.recover_reason = RECOVER_REASON_NONE;
    info.reboot_cnt = 0;
    boot_info_store_put(&info);
    return 0;
}
