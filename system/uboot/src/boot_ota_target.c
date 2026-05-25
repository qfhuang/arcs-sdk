/*
 * OTA 写入目标 dispatcher
 *
 * 按 file->target_kind 把统一接口分发到具体 backend：
 *   - NOR：复用 boot_nvs_*（本质是 boot_flash_* 的薄 wrapper）
 *   - SDRAW：见 boot_ota_target_sdraw.c，仅在 CONFIG_BOOT_OTA_TARGET_SDRAW 开启时编入
 */

#include "boot_ota_target.h"

#include <stddef.h>

#include "boot_nvs.h"
#include "syslog.h"

#ifndef CONFIG_MEM_FLASH_BASE
#define CONFIG_MEM_FLASH_BASE 0x30000000UL
#endif

#ifdef CONFIG_BOOT_OTA_TARGET_SDRAW
/* SDRAW backend 实现：boot_ota_target_sdraw.c */
extern int boot_ota_target_sdraw_validate(uint32_t addr, uint32_t size);
extern int boot_ota_target_sdraw_erase(const ota_file_t *file, uint32_t size);
extern int boot_ota_target_sdraw_write(const ota_file_t *file, uint32_t offset,
                                       const uint8_t *data, uint32_t size);
extern int boot_ota_target_sdraw_read(const ota_file_t *file, uint32_t offset,
                                      uint8_t *dst, uint32_t size);
extern int boot_ota_target_sdraw_finish(const ota_file_t *file);
#endif

int boot_ota_target_validate(ota_target_kind_t kind, uint32_t addr, uint32_t size)
{
    /* 任何 backend 的公共范围检查：非零 + 不溢出 */
    if (size == 0U || addr > UINT32_MAX - size) {
        return -1;
    }

    switch (kind) {
    case OTA_TARGET_NOR:
        return (addr < CONFIG_MEM_FLASH_BASE) ? -1 : 0;
#ifdef CONFIG_BOOT_OTA_TARGET_SDRAW
    case OTA_TARGET_SDRAW:
        return boot_ota_target_sdraw_validate(addr, size);
#endif
    default:
        printk("ota: target kind %d not supported\n", (int)kind);
        return -1;
    }
}

int boot_ota_target_erase(const ota_file_t *file, uint32_t size)
{
    if (file == NULL) {
        return -1;
    }

    switch (file->target_kind) {
    case OTA_TARGET_NOR:
        return boot_nvs_erase(file->part_base, size);
#ifdef CONFIG_BOOT_OTA_TARGET_SDRAW
    case OTA_TARGET_SDRAW:
        return boot_ota_target_sdraw_erase(file, size);
#endif
    default:
        return -1;
    }
}

int boot_ota_target_write(const ota_file_t *file, uint32_t offset,
                          const uint8_t *data, uint32_t size)
{
    if (file == NULL || data == NULL || size == 0U) {
        return -1;
    }

    switch (file->target_kind) {
    case OTA_TARGET_NOR:
        return boot_nvs_write(file->part_base + offset, data, size);
#ifdef CONFIG_BOOT_OTA_TARGET_SDRAW
    case OTA_TARGET_SDRAW:
        return boot_ota_target_sdraw_write(file, offset, data, size);
#endif
    default:
        return -1;
    }
}

int boot_ota_target_read(const ota_file_t *file, uint32_t offset,
                         uint8_t *dst, uint32_t size)
{
    if (file == NULL || dst == NULL || size == 0U) {
        return -1;
    }

    switch (file->target_kind) {
    case OTA_TARGET_NOR:
        boot_nvs_read(dst, (const void *)(uintptr_t)(file->part_base + offset), size);
        return 0;
#ifdef CONFIG_BOOT_OTA_TARGET_SDRAW
    case OTA_TARGET_SDRAW:
        return boot_ota_target_sdraw_read(file, offset, dst, size);
#endif
    default:
        return -1;
    }
}

int boot_ota_target_finish(const ota_file_t *file)
{
    if (file == NULL) {
        return -1;
    }

    switch (file->target_kind) {
    case OTA_TARGET_NOR:
        /* NOR 不需要 flush，每次 boot_nvs_write 已落地 */
        return 0;
#ifdef CONFIG_BOOT_OTA_TARGET_SDRAW
    case OTA_TARGET_SDRAW:
        return boot_ota_target_sdraw_finish(file);
#endif
    default:
        return -1;
    }
}
