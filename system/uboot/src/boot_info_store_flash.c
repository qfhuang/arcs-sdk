/*
 * Flash-backed boot_info_store: 32-bit raw 嵌进 boot_control_store 4KB
 * sector 的 recovery + flags 字节，pack/unpack 走 boot_control_store
 * internal hooks。与 boot_info_store_aon.c 在 CMake 二选一编译。
 *
 * get/put_raw 只动 s_store cache（IRQ-safe）；flush 真擦写 sector，
 * lazy 触发 chip-layer init，禁止在 IRQ context 调。
 */

#include "boot_info_store.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "boot_config.h" /* struct boot_info 完整定义供 typed accessor sizeof */
#include "boot_control_store_internal.h"

#if defined(BOOT_INFO_STORE_HOST_TEST) || defined(BOOT_INFO_STORE_API_BUILD)
#define __boot_ramcode__ /* non-boot build: no early boot RAM section */
#else
#define __boot_ramcode__ __attribute__((section(".boot_f.ramcode")))
#endif

__boot_ramcode__ void boot_info_store_init(void)
{
    (void)boot_control_store_internal_ensure_loaded();
}

__boot_ramcode__ uint32_t boot_info_store_get_raw(void)
{
    return boot_control_store_internal_get_boot_info_raw();
}

__boot_ramcode__ void boot_info_store_put_raw(uint32_t raw)
{
    boot_control_store_internal_put_boot_info_raw(raw);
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
    return boot_control_store_internal_flush();
}

__boot_ramcode__ bool boot_info_store_is_dirty(void)
{
    return boot_control_store_internal_is_dirty();
}
