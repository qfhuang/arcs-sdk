#include "uboot_power_api.h"

#include "../src/boot_config.h"
#include "boot_info_store.h"

extern void sys_platform_sw_full_reset(void);

void uboot_shutdown_request(void)
{
    struct boot_info info;
    boot_info_store_get(&info);
    info.shutdown_req = 1;
    boot_info_store_put(&info);
    /* The reset is about to wipe RAM; persist before it lands. AON
     * backend turns this into a no-op. */
    (void)boot_info_store_flush();

    sys_platform_sw_full_reset();

    while (1) {
        __asm__ volatile("wfi");
    }
}
