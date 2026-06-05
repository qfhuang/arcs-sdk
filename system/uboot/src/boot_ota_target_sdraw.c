/*
 * SDRAW 目标后端
 *
 * 把 OTA 镜像写到 SD 卡的裸扇区（不经文件系统）。
 *
 * 关键约束：
 *   - manifest 中的 addr 必须 sector_size 对齐，size 不要求对齐（末尾 0xFF 填充）
 *   - sector_size 运行时查询，不假设 512
 *   - 跨多个 write 调用累积凑齐 sector 才落盘，最后一个不满 sector 由 finish 刷出
 *
 * 内存策略：
 *   - 用两块 BOOT_OTA_SDRAW_MAX_SECTOR_SIZE 大小的静态 buffer (write 累积 / read RMW)
 *   - 不在写入热路径里 malloc，避免 boot 阶段碎片化和分配失败
 */

#include <stddef.h>
#include <string.h>

#include "boot_ota.h"
#include "lisa_device.h"
#include "lisa_sdmmc.h"
#include "syslog.h"

extern int boot_watchdog_feed(void);

/* SD/SDHC 是 512B；SDXC 4KB 物理块也通常以 512B 暴露。
 * 这里给到 4096 留余量，避免日后碰到 4KB 真实块时炸。*/
#define BOOT_OTA_SDRAW_MAX_SECTOR_SIZE 4096U

static lisa_device_t *g_sdraw_dev;
static uint32_t g_sdraw_sector_size;

/*
 * 当前正在写入的 file 指针（per-file 累积状态的 owner）。
 * 切换 file（erase 进来时）会复位累积 buffer。
 */
static const ota_file_t *g_sdraw_current_file;

/* sector 累积 buffer：尚未凑齐一个 sector 的数据 */
static uint8_t g_sdraw_pending[BOOT_OTA_SDRAW_MAX_SECTOR_SIZE];
static uint32_t g_sdraw_pending_len;
/* g_sdraw_pending 对应的目标 sector 号 */
static uint32_t g_sdraw_pending_sector;

/* read RMW 的临时 sector buffer */
static uint8_t g_sdraw_rw_sector[BOOT_OTA_SDRAW_MAX_SECTOR_SIZE];

static int boot_ota_target_sdraw_ensure_ready(void)
{
    uint32_t sector_size = 0;

    if (g_sdraw_dev != NULL && g_sdraw_sector_size != 0U) {
        return 0;
    }

    g_sdraw_dev = lisa_device_get("sdmmc0");
    if (g_sdraw_dev == NULL) {
        printk("ota: sdraw device sdmmc0 not found\n");
        return -1;
    }

    if (lisa_sdmmc_probe(g_sdraw_dev) != 0) {
        printk("ota: sdraw probe failed\n");
        g_sdraw_dev = NULL;
        return -1;
    }

    if (lisa_sdmmc_get_sector_size(g_sdraw_dev, &sector_size) != 0 ||
        sector_size == 0U || sector_size > BOOT_OTA_SDRAW_MAX_SECTOR_SIZE) {
        printk("ota: sdraw sector size unsupported (%u)\n", sector_size);
        g_sdraw_dev = NULL;
        return -1;
    }

    g_sdraw_sector_size = sector_size;
    return 0;
}

static void boot_ota_target_sdraw_reset_pending(void)
{
    g_sdraw_pending_len = 0;
    g_sdraw_pending_sector = 0;
    g_sdraw_current_file = NULL;
}

int boot_ota_target_sdraw_validate(uint32_t addr, uint32_t size)
{
    if (boot_ota_target_sdraw_ensure_ready() != 0) {
        return -1;
    }

    if (addr % g_sdraw_sector_size != 0U) {
        printk("ota: sdraw addr 0x%x not aligned to sector %u\n",
               addr, g_sdraw_sector_size);
        return -1;
    }

    (void)size;  /* size 不要求 sector 对齐：write 末尾 0xFF 填充 */
    return 0;
}

int boot_ota_target_sdraw_erase(const ota_file_t *file, uint32_t size)
{
    /* SD 卡 write 即覆盖语义，不需要显式擦除。
     * 这里复用 erase 调用作为"开始写入新 file"的信号，复位累积状态。 */
    (void)size;

    if (boot_ota_target_sdraw_ensure_ready() != 0) {
        return -1;
    }

    boot_ota_target_sdraw_reset_pending();
    g_sdraw_current_file = file;
    return 0;
}

/*
 * 把 g_sdraw_pending 当前一整个 sector 落盘后，复位 pending_len 并把
 * pending_sector++。调用方需保证 pending 已凑满一个 sector。
 */
static int boot_ota_target_sdraw_flush_full_sector(void)
{
    int r;

    if (g_sdraw_pending_len != g_sdraw_sector_size) {
        return -1;
    }

    boot_watchdog_feed();
    r = lisa_sdmmc_write(g_sdraw_dev, g_sdraw_pending, g_sdraw_pending_sector, 1);
    if (r != 0) {
        printk("ota: sdraw write sector %u failed (%d)\n", g_sdraw_pending_sector, r);
        return -1;
    }

    g_sdraw_pending_sector++;
    g_sdraw_pending_len = 0;
    return 0;
}

int boot_ota_target_sdraw_write(const ota_file_t *file, uint32_t offset,
                                const uint8_t *data, uint32_t size)
{
    uint32_t sector_size;
    uint32_t pending_start_byte;
    uint32_t remaining = size;
    const uint8_t *src = data;

    if (boot_ota_target_sdraw_ensure_ready() != 0) {
        return -1;
    }

    if (file != g_sdraw_current_file) {
        printk("ota: sdraw write without erase (file=%p, current=%p)\n",
               (const void *)file, (const void *)g_sdraw_current_file);
        return -1;
    }

    sector_size = g_sdraw_sector_size;

    /* 不变式：每次凑齐一个 sector 后立即 flush 并 sector++，
     * 所以 pending buffer 在调用之间永远从 sector 起点开始。
     * 因此本次 write 进来时，pending 起点的全局字节地址必须是：
     *     pending_start = file->part_base + offset - pending_len
     * 且 pending_start 必须是 sector_size 的倍数。 */
    pending_start_byte = file->part_base + offset;
    if (pending_start_byte < g_sdraw_pending_len) {
        printk("ota: sdraw write underflow at offset 0x%x\n", offset);
        return -1;
    }
    pending_start_byte -= g_sdraw_pending_len;
    if (pending_start_byte % sector_size != 0U) {
        printk("ota: sdraw write offset 0x%x out of sequence (start 0x%x)\n",
               offset, pending_start_byte);
        return -1;
    }
    if (g_sdraw_pending_len > 0U &&
        g_sdraw_pending_sector != pending_start_byte / sector_size) {
        printk("ota: sdraw pending sector mismatch (have %u, want %u)\n",
               g_sdraw_pending_sector, pending_start_byte / sector_size);
        return -1;
    }
    if (g_sdraw_pending_len == 0U) {
        g_sdraw_pending_sector = pending_start_byte / sector_size;
    }

    while (remaining > 0U) {
        uint32_t space = sector_size - g_sdraw_pending_len;
        uint32_t take = remaining < space ? remaining : space;

        memcpy(&g_sdraw_pending[g_sdraw_pending_len], src, take);
        g_sdraw_pending_len += take;
        src += take;
        remaining -= take;

        if (g_sdraw_pending_len == sector_size) {
            if (boot_ota_target_sdraw_flush_full_sector() != 0) {
                return -1;
            }
        }
    }

    return 0;
}

int boot_ota_target_sdraw_finish(const ota_file_t *file)
{
    if (g_sdraw_dev == NULL || g_sdraw_sector_size == 0U) {
        /* 未曾写过任何东西 (例如 file_size==0 或 erase 失败提前返回) */
        return 0;
    }

    if (file != g_sdraw_current_file) {
        /* 未在 erase 中开仓的 file 不允许 finish */
        return -1;
    }

    if (g_sdraw_pending_len > 0U) {
        /* 末尾不足整 sector：尾部 0xFF 填充，落盘最后一个 sector */
        memset(&g_sdraw_pending[g_sdraw_pending_len], 0xFF,
               g_sdraw_sector_size - g_sdraw_pending_len);
        g_sdraw_pending_len = g_sdraw_sector_size;
        if (boot_ota_target_sdraw_flush_full_sector() != 0) {
            return -1;
        }
    }

    boot_ota_target_sdraw_reset_pending();
    return 0;
}

int boot_ota_target_sdraw_read(const ota_file_t *file, uint32_t offset,
                               uint8_t *dst, uint32_t size)
{
    uint32_t sector_size;
    uint32_t byte_addr;
    uint32_t cur_sector;
    uint32_t in_sector_offset;
    uint32_t remaining = size;
    uint8_t *out = dst;

    if (boot_ota_target_sdraw_ensure_ready() != 0) {
        return -1;
    }

    sector_size = g_sdraw_sector_size;
    byte_addr = file->part_base + offset;
    cur_sector = byte_addr / sector_size;
    in_sector_offset = byte_addr % sector_size;

    while (remaining > 0U) {
        uint32_t copy_len;

        boot_watchdog_feed();
        if (lisa_sdmmc_read(g_sdraw_dev, g_sdraw_rw_sector, cur_sector, 1) != 0) {
            printk("ota: sdraw read sector %u failed\n", cur_sector);
            return -1;
        }

        copy_len = sector_size - in_sector_offset;
        if (copy_len > remaining) {
            copy_len = remaining;
        }
        memcpy(out, &g_sdraw_rw_sector[in_sector_offset], copy_len);

        out += copy_len;
        remaining -= copy_len;
        cur_sector++;
        in_sector_offset = 0;
    }

    return 0;
}
