/*
 * AON-backed boot_info_store: 32-bit raw 直接住在 REG_AON_DIG_RSVD4。
 * 无 cache、无 flush 工作；与 boot_info_store_flash.c 在 CMake 二选一编译。
 *
 * 历史包袱：PM dual-core deep sleep 会让 PM 核劫持 RSVD4 装唤醒入口，
 * resume 后 boot_info 被破坏 → 这时应换 FLASH 后端。AON 实现保留作为
 * 不带 flash 后端 / pre-PM 场景的极简部署路径。
 */

#include "boot_info_store.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "boot_config.h" /* struct boot_info 完整定义供 typed accessor sizeof */

#ifndef BOOT_INFO_STORE_HOST_TEST
#include "arcs_ap.h"
#endif

/* boot_info_store 在 boot_f 跑（PSRAM shadow 未上线），必须钉
 * .boot_f.ramcode。host test 没这段，attribute 退化成空。 */
#if defined(BOOT_INFO_STORE_HOST_TEST) || defined(BOOT_INFO_STORE_API_BUILD)
#define __boot_ramcode__ /* non-boot build: no early boot RAM section */
#else
#define __boot_ramcode__ __attribute__((section(".boot_f.ramcode")))
#endif

/* weak: host test 用一个 fixture 变量替换实际 AON 寄存器。 */
__attribute__((weak)) volatile uint32_t *boot_info_store_aon_reg(void)
{
#ifdef BOOT_INFO_STORE_HOST_TEST
    static uint32_t s_test_reg;
    return &s_test_reg;
#else
    return &IP_AON_CTRL->REG_AON_DIG_RSVD4.all;
#endif
}

__boot_ramcode__ void boot_info_store_init(void)
{
    /* AON register survives reset; nothing to load. */
}

__boot_ramcode__ uint32_t boot_info_store_get_raw(void)
{
    volatile uint32_t *reg = boot_info_store_aon_reg();
    return reg ? *reg : 0u;
}

__boot_ramcode__ void boot_info_store_put_raw(uint32_t raw)
{
    volatile uint32_t *reg = boot_info_store_aon_reg();
    if (reg != NULL) {
        *reg = raw;
    }
}

__boot_ramcode__ void boot_info_store_get(struct boot_info *out)
{
    if (out == NULL) {
        return;
    }
    uint32_t raw = boot_info_store_get_raw();
    memcpy(out, &raw, sizeof(*out));
}

__boot_ramcode__ void boot_info_store_put(const struct boot_info *in)
{
    if (in == NULL) {
        return;
    }
    uint32_t raw;
    memcpy(&raw, in, sizeof(*in));
    boot_info_store_put_raw(raw);
}

__boot_ramcode__ int boot_info_store_flush(void)
{
    /* AON is always coherent — no flush needed. */
    return 0;
}

__boot_ramcode__ bool boot_info_store_is_dirty(void)
{
    return false;
}
