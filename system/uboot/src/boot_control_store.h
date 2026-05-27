#ifndef __BOOT_CONTROL_STORE_H__
#define __BOOT_CONTROL_STORE_H__

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "boot_ota_request.h"

#define BOOT_CONTROL_STORE_SECTOR_SIZE 0x1000U
#define BOOT_CONTROL_STORE_MAGIC       0x42435453U
#define BOOT_CONTROL_STORE_VERSION     4U

/* enabled 保持 v3 字节位置，v3->v4 迁移 byte-compatible */
typedef struct {
    uint8_t enabled;
    uint8_t req;
    uint8_t recover_reason;
    uint8_t reboot_cnt;
} __attribute__((packed)) boot_recovery_record_t;

/* boot_info flags 拆出来打包成 1 字节，原来散在 AON raw 的 bits 16/17/29/30 */
typedef struct {
    uint8_t ota_pending       : 1;
    uint8_t shutdown_req      : 1;
    uint8_t handshake_timeout : 1;
    uint8_t boot_wdt          : 1;
    uint8_t reserved          : 4;
} __attribute__((packed)) boot_flags_t;

typedef struct {
    uint32_t magic;
    uint32_t version;
    boot_ota_request_record_t ota_request;
    uboot_ota_failure_info_t ota_failure_info;
    boot_recovery_record_t recovery;
    boot_flags_t flags;
    uint8_t boot_mode;       /* boot_mode_t enum value */
    uint8_t reserved_pad[2]; /* 4-byte align before crc32 */
    uint32_t crc32;
    uint8_t reserved[BOOT_CONTROL_STORE_SECTOR_SIZE -
                     (sizeof(uint32_t) * 3 + sizeof(boot_ota_request_record_t) +
                      sizeof(uboot_ota_failure_info_t) + sizeof(boot_recovery_record_t) +
                      sizeof(boot_flags_t) + 1U + 2U)];
} __attribute__((packed)) boot_control_store_flash_t;

/* v3 read-only 兼容布局，crc32 偏移和 recovery shape 与 v4 不同 */
typedef struct {
    uint32_t magic;
    uint32_t version;
    boot_ota_request_record_t ota_request;
    uboot_ota_failure_info_t ota_failure_info;
    struct {
        uint8_t enabled;
        uint8_t reserved[3];
    } __attribute__((packed)) recovery;
    uint32_t crc32;
} __attribute__((packed)) boot_control_store_flash_v3_t;

int boot_control_store_save(const boot_ota_request_record_t *record);
int boot_control_store_load(boot_ota_request_record_t *record);
int boot_control_store_clear(void);
int boot_control_store_get_mode(boot_mode_t *mode);
int boot_control_store_set_mode(boot_mode_t mode);
int boot_control_store_get_failure(uboot_ota_failure_info_t *info);
int boot_control_store_set_failure(const uboot_ota_failure_info_t *info);
int boot_control_store_clear_failure(void);
int boot_control_store_get_recovery(bool *enabled);
int boot_control_store_set_recovery(bool enabled);

/* CRC32 IEEE 802.3 (poly 0xEDB88320)。always_inline 避免在调用方 TU 产生
 * 默认段 out-of-line 拷贝——boot_f 调用方会指向非 .boot_f 地址，pre-PSRAM
 * 调到就 fault */
__attribute__((always_inline))
static inline uint32_t boot_control_store_calc_crc32(const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t crc = 0xFFFFFFFFu;

    for (size_t i = 0; i < len; i++) {
        crc ^= p[i];
        for (int j = 0; j < 8; j++) {
            crc = (crc >> 1) ^ (0xEDB88320u & -(crc & 1u));
        }
    }
    return ~crc;
}

#ifdef CONFIG_BOOT_CONTROL_STORE_BASE_ADDR
/* magic+version+CRC32 三段校验。接受 v3/v4，v2 由 .c 侧 load_and_migrate 处理。
 * CRC 必须查：erase-then-write 中途掉电会留下 magic/version 已落但 CRC 未
 * 落的 torn sector，只看 magic 会误判有效，CRC mismatch 收敛到 magic mismatch
 * 已有的 "raw=0 / no recovery" 路径。 */
__attribute__((always_inline))
static inline bool boot_control_store_first_stage_sector_valid(
    const boot_control_store_flash_t *store)
{
    size_t crc_offset;
    uint32_t stored_crc;

    if (store->magic != BOOT_CONTROL_STORE_MAGIC) {
        return false;
    }

    if (store->version == BOOT_CONTROL_STORE_VERSION) {
        crc_offset = offsetof(boot_control_store_flash_t, crc32);
        stored_crc = store->crc32;
    } else if (store->version == 3U) {
        /* v3's crc32 sits at a different struct offset than v4. Read it
         * byte-wise to stay alignment-agnostic across the legacy layout. */
        crc_offset = offsetof(boot_control_store_flash_v3_t, crc32);
        const uint8_t *base = (const uint8_t *)store;
        stored_crc = (uint32_t)base[crc_offset]
                   | ((uint32_t)base[crc_offset + 1U] << 8)
                   | ((uint32_t)base[crc_offset + 2U] << 16)
                   | ((uint32_t)base[crc_offset + 3U] << 24);
    } else {
        return false;
    }

    return boot_control_store_calc_crc32(store, crc_offset) == stored_crc;
}

/* First-stage readers：直接走 flash XIP，boot_f 在 .c 实现搬到 PSRAM 之前用。
 * v3 sector 把新增字段当 0 读，与 AON post-POR all-clear 语义一致 */
static inline bool boot_control_store_first_stage_persistent_recovery(void)
{
    const boot_control_store_flash_t *store =
        (const boot_control_store_flash_t *)CONFIG_BOOT_CONTROL_STORE_BASE_ADDR;

    if (!boot_control_store_first_stage_sector_valid(store)) {
        return false;
    }
    return store->recovery.enabled != 0u;
}

/* 把 sector 内的 recovery + flags 字段 pack 成 struct boot_info 的 32-bit raw
 * 布局（见 boot_config.h），sector 无效时返回 0 */
static inline uint32_t boot_control_store_first_stage_get_boot_info_raw(void)
{
    const boot_control_store_flash_t *store =
        (const boot_control_store_flash_t *)CONFIG_BOOT_CONTROL_STORE_BASE_ADDR;
    uint32_t raw = 0u;

    if (!boot_control_store_first_stage_sector_valid(store)) {
        return 0u;
    }

    /* bit 排布见 struct boot_info @ boot_config.h */
    raw |= (uint32_t)store->recovery.reboot_cnt & 0xFFu;
    raw |= ((uint32_t)store->recovery.recover_reason & 0xFFu) << 8;

    if (store->version == BOOT_CONTROL_STORE_VERSION) {
        raw |= ((uint32_t)store->flags.ota_pending & 0x1u) << 16;
        raw |= ((uint32_t)store->flags.shutdown_req & 0x1u) << 17;
        raw |= ((uint32_t)store->flags.handshake_timeout & 0x1u) << 29;
        raw |= ((uint32_t)store->flags.boot_wdt & 0x1u) << 30;
    }
    raw |= ((uint32_t)store->recovery.req & 0x1u) << 31;

    return raw;
}
#endif

#endif /* __BOOT_CONTROL_STORE_H__ */
