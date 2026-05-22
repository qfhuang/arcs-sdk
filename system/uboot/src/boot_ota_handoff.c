#include "boot_ota_handoff.h"

#include "boot_config.h"
#include "boot_info_store.h"

static uint32_t boot_ota_handoff_request_mask(void)
{
    union {
        struct boot_info info;
        uint32_t raw;
    } bits = {0};

    bits.info.req = 1;
    return bits.raw;
}

static uint32_t boot_ota_handoff_pending_mask(void)
{
    union {
        struct boot_info info;
        uint32_t raw;
    } bits = {0};

    bits.info.ota_pending = 1;
    return bits.raw;
}

int boot_ota_handoff_request_upgrade_reboot(void)
{
    uint32_t value = boot_info_store_get_raw();
    value |= boot_ota_handoff_request_mask();
    value |= boot_ota_handoff_pending_mask();
    boot_info_store_put_raw(value);
    /* FLASH backend: persist before caller issues reset. AON: no-op. */
    (void)boot_info_store_flush();
    return 0;
}

bool boot_ota_handoff_consume_upgrade_request(void)
{
    uint32_t value = boot_info_store_get_raw();

    if ((value & boot_ota_handoff_request_mask()) == 0) {
        return false;
    }

    value &= ~boot_ota_handoff_request_mask();
    boot_info_store_put_raw(value);
    /* 紧接着进 second-stage OTA，不 reset，flush 推迟到 reboot 之前 */
    return true;
}

bool boot_ota_handoff_has_pending_update(void)
{
    return (boot_info_store_get_raw() & boot_ota_handoff_pending_mask()) != 0;
}

void boot_ota_handoff_clear_pending_update(void)
{
    uint32_t value = boot_info_store_get_raw();
    value &= ~boot_ota_handoff_pending_mask();
    boot_info_store_put_raw(value);
    /* main.c 调到这之后立刻 sw_full_reset；flash backend 必须先 flush，
     * 否则 cache put 落不到 sector，下次 boot 看到 pending=1 死循环。
     * AON backend 为 no-op */
    (void)boot_info_store_flush();
}

bool boot_ota_handoff_should_enter_second_stage(void)
{
    if (boot_ota_handoff_consume_upgrade_request()) {
        return true;
    }

    return boot_ota_handoff_has_pending_update();
}
