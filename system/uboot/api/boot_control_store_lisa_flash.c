#include "boot_control_store.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "boot_control_store_internal.h"
#include "lisa_device.h"
#include "lisa_flash.h"

#ifndef CONFIG_MEM_FLASH_BASE
#define CONFIG_MEM_FLASH_BASE 0x30000000UL
#endif

#if defined(CONFIG_SOC_VENUSA) && (CONFIG_SOC_VENUSA == 1)
#ifndef CONFIG_LISA_FLASH_VENUSA_FLASH_PHYS_ADDR
#define CONFIG_LISA_FLASH_VENUSA_FLASH_PHYS_ADDR CONFIG_MEM_FLASH_BASE
#endif
#define BOOT_CONTROL_STORE_FLASH_PHYS_ADDR CONFIG_LISA_FLASH_VENUSA_FLASH_PHYS_ADDR
#else
#ifndef CONFIG_LISA_FLASH_ARCS_FLASH_PHYS_ADDR
#define CONFIG_LISA_FLASH_ARCS_FLASH_PHYS_ADDR CONFIG_MEM_FLASH_BASE
#endif
#define BOOT_CONTROL_STORE_FLASH_PHYS_ADDR CONFIG_LISA_FLASH_ARCS_FLASH_PHYS_ADDR
#endif

_Static_assert(sizeof(boot_control_store_flash_t) == BOOT_CONTROL_STORE_SECTOR_SIZE,
               "boot_control_store_flash_t must be 4KB");

/* Legacy v2 layout — identical to v3 except no recovery field before crc32.
 * Read-time only; mirrors the boot-side definition in
 * src/boot_control_store_flash.c and must stay in sync. */
typedef struct {
    uint32_t magic;
    uint32_t version;
    boot_ota_request_record_t ota_request;
    uboot_ota_failure_info_t ota_failure_info;
    uint32_t crc32;
    uint8_t reserved[BOOT_CONTROL_STORE_SECTOR_SIZE -
                     (sizeof(uint32_t) * 3 + sizeof(boot_ota_request_record_t) +
                      sizeof(uboot_ota_failure_info_t))];
} __attribute__((packed)) boot_control_store_flash_v2_t;

_Static_assert(sizeof(boot_control_store_flash_v2_t) == BOOT_CONTROL_STORE_SECTOR_SIZE,
               "boot_control_store_flash_v2_t must be 4KB");

/* 4 KB cache 放 PSRAM 省 app SRAM；OTA API serialize 调用，无并发 */
static boot_control_store_flash_t s_store __attribute__((section(".psram.bss")));
static bool s_loaded;
static bool s_dirty;

/* Thin wrapper around the inline helper in boot_control_store.h to keep
 * the original local symbol name; the inline body is always_inline so the
 * code lands in this TU's default section like the previous local copy. */
static uint32_t calculate_crc32(const void *data, size_t len)
{
    return boot_control_store_calc_crc32(data, len);
}

static size_t boot_control_store_flash_offset(void)
{
    return CONFIG_BOOT_CONTROL_STORE_BASE_ADDR - BOOT_CONTROL_STORE_FLASH_PHYS_ADDR;
}

static lisa_device_t *get_flash_device(void)
{
    return lisa_device_get("flash0");
}

static void set_failure_none(uboot_ota_failure_info_t *info)
{
    memset(info, 0, sizeof(*info));
    info->reason = UBOOT_OTA_FAILURE_NONE;
    info->detail = UBOOT_OTA_FAILURE_DETAIL_NONE;
}

static void write_failure_info(boot_control_store_flash_t *store,
                               const uboot_ota_failure_info_t *info)
{
    memcpy((uint8_t *)store + offsetof(boot_control_store_flash_t, ota_failure_info),
           info,
           sizeof(*info));
}

static void read_failure_info(const boot_control_store_flash_t *store, uboot_ota_failure_info_t *info)
{
    memcpy(info,
           (const uint8_t *)store + offsetof(boot_control_store_flash_t, ota_failure_info),
           sizeof(*info));
}

static void clear_boot_info_fields(boot_control_store_flash_t *store)
{
    store->recovery.req = 0u;
    store->recovery.recover_reason = 0u;
    store->recovery.reboot_cnt = 0u;
    memset(&store->flags, 0, sizeof(store->flags));
    store->boot_mode = (uint8_t)BOOT_MODE_NORMAL;
    memset(store->reserved_pad, 0, sizeof(store->reserved_pad));
}

static void init_store(boot_control_store_flash_t *store)
{
    uboot_ota_failure_info_t info;

    memset(store, 0xFF, sizeof(*store));
    store->magic = BOOT_CONTROL_STORE_MAGIC;
    store->version = BOOT_CONTROL_STORE_VERSION;
    store->recovery.enabled = 0u;
    clear_boot_info_fields(store);
    set_failure_none(&info);
    write_failure_info(store, &info);
}

static int load_and_migrate(void)
{
    lisa_device_t *dev = get_flash_device();
    size_t flash_offset, crc_offset;
    uint32_t crc, stored_crc;

    if (dev == NULL) {
        return -1;
    }

    flash_offset = boot_control_store_flash_offset();
    if (lisa_flash_read(dev, flash_offset, &s_store, sizeof(s_store)) != 0) {
        return -1;
    }

    if (s_store.magic != BOOT_CONTROL_STORE_MAGIC) {
        return -1;
    }

    if (s_store.version == BOOT_CONTROL_STORE_VERSION) {
        crc_offset = offsetof(boot_control_store_flash_t, crc32);
        stored_crc = s_store.crc32;
    } else if (s_store.version == 3U) {
        crc_offset = offsetof(boot_control_store_flash_v3_t, crc32);
        memcpy(&stored_crc, (const uint8_t *)&s_store + crc_offset, sizeof(stored_crc));
    } else if (s_store.version == 2U) {
        crc_offset = offsetof(boot_control_store_flash_v2_t, crc32);
        memcpy(&stored_crc, (const uint8_t *)&s_store + crc_offset, sizeof(stored_crc));
    } else {
        return -1;
    }

    crc = calculate_crc32(&s_store, crc_offset);
    if (crc != stored_crc) {
        return -1;
    }

    if (s_store.version == 3U) {
        clear_boot_info_fields(&s_store);
        s_store.version = BOOT_CONTROL_STORE_VERSION;
        s_dirty = true;
    } else if (s_store.version == 2U) {
        s_store.recovery.enabled = 0u;
        clear_boot_info_fields(&s_store);
        s_store.version = BOOT_CONTROL_STORE_VERSION;
        s_dirty = true;
    }

    return 0;
}

static void ensure_loaded_or_init(void)
{
    if (s_loaded) {
        return;
    }
    if (load_and_migrate() != 0) {
        init_store(&s_store);
    }
    s_loaded = true;
}

static int write_store(void)
{
    lisa_device_t *dev = get_flash_device();
    size_t flash_offset;

    if (dev == NULL) {
        return -1;
    }

    flash_offset = boot_control_store_flash_offset();
    s_store.crc32 = calculate_crc32(&s_store, offsetof(boot_control_store_flash_t, crc32));

    if (lisa_flash_erase(dev, flash_offset, BOOT_CONTROL_STORE_SECTOR_SIZE) != 0) {
        return -1;
    }

    if (lisa_flash_write(dev, flash_offset, &s_store, sizeof(s_store)) != 0) {
        return -1;
    }

    s_dirty = false;
    return 0;
}

int boot_control_store_save(const boot_ota_request_record_t *record)
{
    if (record == NULL) {
        return -1;
    }

    ensure_loaded_or_init();
    s_store.ota_request = *record;
    return write_store();
}

int boot_control_store_load(boot_ota_request_record_t *record)
{
    if (record == NULL) {
        return -1;
    }

    if (!s_loaded) {
        if (load_and_migrate() != 0) {
            return -1;
        }
        s_loaded = true;
    }

    *record = s_store.ota_request;
    return 0;
}

int boot_control_store_clear(void)
{
    ensure_loaded_or_init();
    memset(&s_store.ota_request, 0, sizeof(s_store.ota_request));
    s_store.boot_mode = (uint8_t)BOOT_MODE_NORMAL;
    return write_store();
}

int boot_control_store_get_mode(boot_mode_t *mode)
{
    if (mode == NULL) {
        return -1;
    }

    ensure_loaded_or_init();
    *mode = (boot_mode_t)s_store.boot_mode;
    return 0;
}

int boot_control_store_set_mode(boot_mode_t mode)
{
    ensure_loaded_or_init();
    s_store.boot_mode = (uint8_t)mode;
    return write_store();
}

int boot_control_store_get_failure(uboot_ota_failure_info_t *info)
{
    if (info == NULL) {
        return -1;
    }

    if (!s_loaded) {
        if (load_and_migrate() != 0) {
            set_failure_none(info);
            return 0;
        }
        s_loaded = true;
    }

    read_failure_info(&s_store, info);
    return 0;
}

int boot_control_store_set_failure(const uboot_ota_failure_info_t *info)
{
    if (info == NULL) {
        return -1;
    }

    ensure_loaded_or_init();
    write_failure_info(&s_store, info);
    return write_store();
}

int boot_control_store_clear_failure(void)
{
    uboot_ota_failure_info_t info;

    ensure_loaded_or_init();
    set_failure_none(&info);
    write_failure_info(&s_store, &info);
    return write_store();
}

int boot_control_store_get_recovery(bool *enabled)
{
    if (enabled == NULL) {
        return -1;
    }

    if (!s_loaded) {
        if (load_and_migrate() != 0) {
            *enabled = false;
            return 0;
        }
        s_loaded = true;
    }

    *enabled = (s_store.recovery.enabled != 0);
    return 0;
}

int boot_control_store_set_recovery(bool enabled)
{
    ensure_loaded_or_init();
    s_store.recovery.enabled = enabled ? 1U : 0U;
    return write_store();
}

/* ------------------------------------------------------------------ */
/* Internal hooks consumed by boot_info_backend_flash.c.                 */
/* ------------------------------------------------------------------ */

int boot_control_store_internal_ensure_loaded(void)
{
    if (s_loaded) {
        return 0;
    }
    if (load_and_migrate() != 0) {
        init_store(&s_store);
        s_loaded = true;
        return -1;
    }
    s_loaded = true;
    return 0;
}

uint32_t boot_control_store_internal_get_boot_info_raw(void)
{
    if (!s_loaded) {
        return boot_control_store_first_stage_get_boot_info_raw();
    }
    uint32_t raw = 0u;
    raw |= (uint32_t)s_store.recovery.reboot_cnt & 0xFFu;
    raw |= ((uint32_t)s_store.recovery.recover_reason & 0xFFu) << 8;
    raw |= ((uint32_t)s_store.flags.ota_pending & 0x1u) << 16;
    raw |= ((uint32_t)s_store.flags.shutdown_req & 0x1u) << 17;
    raw |= ((uint32_t)s_store.flags.handshake_timeout & 0x1u) << 29;
    raw |= ((uint32_t)s_store.flags.boot_wdt & 0x1u) << 30;
    raw |= ((uint32_t)s_store.recovery.req & 0x1u) << 31;
    return raw;
}

void boot_control_store_internal_put_boot_info_raw(uint32_t raw)
{
    (void)boot_control_store_internal_ensure_loaded();
    s_store.recovery.reboot_cnt     = (uint8_t)(raw & 0xFFu);
    s_store.recovery.recover_reason = (uint8_t)((raw >> 8) & 0xFFu);
    s_store.flags.ota_pending       = (raw >> 16) & 0x1u;
    s_store.flags.shutdown_req      = (raw >> 17) & 0x1u;
    s_store.flags.handshake_timeout = (raw >> 29) & 0x1u;
    s_store.flags.boot_wdt          = (raw >> 30) & 0x1u;
    s_store.recovery.req            = (uint8_t)((raw >> 31) & 0x1u);
    s_dirty = true;
}

int boot_control_store_internal_flush(void)
{
    if (!s_dirty) {
        return 0;
    }
    return write_store();
}

bool boot_control_store_internal_is_dirty(void)
{
    return s_dirty;
}
