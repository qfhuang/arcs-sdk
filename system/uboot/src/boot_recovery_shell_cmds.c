#include "shell.h"
#include "chip.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "FreeRTOS.h"
#include "task.h"
#include "timers.h"
#include "semphr.h"

#include "PowerManager.h"
#include "boot_config.h"
#include "boot_control_store.h"
#include "boot_flash.h"
#include "boot_info_store.h"
#include "boot_md5.h"
#ifdef CONFIG_BOOT_SHA256
#include "sha256.h"
#endif
#include "sysheap.h"
#include "boot_version.h"
#include "adb/adb_sync_ext_disk.h"

#define ROOT_CMD (1 << 0)

SHELL_EXPORT_USER(ROOT_CMD, root, listenai, root);

#ifdef BOOT_RECOVERY_SHELL_CMDS_UNIT_TEST
#define BOOT_RECOVERY_SHELL_TESTABLE
#else
#define BOOT_RECOVERY_SHELL_TESTABLE static
#endif

static uint8_t boot_upgrade_mode;
static uint32_t boot_handshake_ok;
static uint8_t boot_need_handshake;
static uint8_t boot_handshake_timeout_backup;

extern int boot_watchdog_feed(void);

bool boot_handshake_is_need(void)
{
    return boot_need_handshake != 0;
}

bool boot_handshake_is_ok(void)
{
    return boot_handshake_ok != 0;
}

void boot_handshake(bool ok)
{
    boot_handshake_ok = ok ? 1u : 0u;
}

static void boot_upgrade_mode_set(bool enter)
{
    boot_upgrade_mode = enter ? 1u : 0u;
}

uint8_t boot_upgrade_mode_get(void)
{
    return boot_upgrade_mode;
}

static bool boot_recovery_shell_arg_match(const char *arg, const char *full)
{
    if (arg == NULL || full == NULL || arg[0] == '\0') {
        return false;
    }

    return strncmp(full, arg, strlen(arg)) == 0;
}

BOOT_RECOVERY_SHELL_TESTABLE int boot_recovery_shell_upgrade_command(int argc, char *argv[])
{
    Shell *sh = shellGetCurrent();

    if (argc != 2) {
        shellPrint(sh, "Usage: upgrade [enter/exit/status]\r\n");
        return -1;
    }

    if (boot_recovery_shell_arg_match(argv[1], "enter")) {
        shellPrint(sh, "upgrade enter successfully\r\n");
        boot_upgrade_mode_set(true);
        return 0;
    }

    if (boot_recovery_shell_arg_match(argv[1], "exit")) {
        shellPrint(sh, "upgrade exit successfully\r\n");
        boot_upgrade_mode_set(false);
        return 0;
    }

    if (boot_recovery_shell_arg_match(argv[1], "status")) {
        shellPrint(sh, "upgrade status: %s\r\n",
                   boot_upgrade_mode_get() ? "enter" : "exit");
        return 0;
    }

    shellPrint(sh, "Usage: upgrade [enter/exit/status]\r\n");
    return -1;
}
SHELL_EXPORT_CMD(SHELL_CMD_PERMISSION(ROOT_CMD) | SHELL_CMD_TYPE(SHELL_TYPE_CMD_MAIN) |
                     SHELL_CMD_DISABLE_RETURN,
                 upgrade, boot_recovery_shell_upgrade_command, upgrade boot);

static bool boot_recovery_shell_raw_disk_access(const char *path)
{
    return path != NULL && strncmp(path, "/RAW/", strlen("/RAW/")) == 0;
}

BOOT_RECOVERY_SHELL_TESTABLE int boot_recovery_shell_raw_disk_get_info_by_path(char *path, char **name,
                                                                                uint64_t *addr, uint64_t *size)
{
    char *disk_end;
    char *addr_token;
    char *size_token;
    char *endptr = NULL;

    if (path == NULL || name == NULL || addr == NULL || size == NULL) {
        return -1;
    }

    if (strncmp(path, "/RAW/", strlen("/RAW/")) != 0) {
        return -1;
    }

    *addr = 0;
    *size = 0;
    *name = path + strlen("/RAW/");
    if ((*name)[0] == '\0') {
        return -1;
    }

    disk_end = strchr(*name, '/');
    if (disk_end == NULL || disk_end == *name) {
        return -1;
    }
    *disk_end = '\0';

    addr_token = disk_end + 1;
    size_token = strchr(addr_token, '/');
    if (size_token == NULL || size_token == addr_token) {
        return -1;
    }
    *size_token = '\0';
    size_token++;
    if (size_token[0] == '\0' || strchr(size_token, '/') != NULL) {
        return -1;
    }

    *addr = strtoull(addr_token, &endptr, 16);
    if (endptr == addr_token || *endptr != '\0') {
        return -1;
    }

    *size = strtoull(size_token, &endptr, 16);
    if (endptr == size_token || *endptr != '\0' || *size == 0u) {
        return -1;
    }

    return 0;
}

BOOT_RECOVERY_SHELL_TESTABLE int boot_recovery_shell_info_command(int argc, char *argv[])
{
    Shell *sh = shellGetCurrent();
    struct boot_info info;
    boot_info_store_get(&info);
    struct adb_sync_raw_flash_stats raw_flash_stats;

    if (argc == 2 && boot_recovery_shell_arg_match(argv[1], "reason")) {
        shellPrint(sh, "reason: %d, handshake_timeout: %d\r\n",
                   info.recover_reason, boot_handshake_timeout_backup);
        return 0;
    }

    if (argc == 2 && boot_recovery_shell_arg_match(argv[1], "version")) {
        shellPrint(sh, "version: %d.%d.%d\r\n", VERSION_MAJOR, VERSION_MINOR, VERSION_BUILD);
        shellPrint(sh, "commit: %s\r\n", VERSION_COMMIT);
        return 0;
    }

    if (argc == 2 && boot_recovery_shell_arg_match(argv[1], "rawflash")) {
        adb_sync_raw_flash_stats_get(&raw_flash_stats);
        shellPrint(sh, "rawflash bytes=%llu total_ms=%u erase_ms=%u write_ms=%u\r\n",
                   (unsigned long long)raw_flash_stats.bytes,
                   raw_flash_stats.total_ms,
                   raw_flash_stats.erase_ms,
                   raw_flash_stats.write_ms);
        return 0;
    }

    if (argc == 2 && boot_recovery_shell_arg_match(argv[1], "sn")) {
        extern const char *device_id_str_get(void);
        shellPrint(sh, "serial num: %s\r\n", device_id_str_get());
        return 0;
    }

    if (argc == 2 && boot_recovery_shell_arg_match(argv[1], "flash")) {
        uint32_t size;
        uint32_t jedec_id;
        int r = boot_flash_size_get(&size);
        if (r) {
            shellPrint(sh, "flash size get failed\r\n");
            return -1;
        }
        const char *unit = size >= (1 * 1024 * 1024) ? "MB" : "KB";
        uint32_t size_val = size >= (1 * 1024 * 1024) ? size / (1 * 1024 * 1024)
                                                      : size / 1024;
        shellPrint(sh, "size: %u%s\r\n", size_val, unit);
        r = boot_flash_jedec_id_get(0, &jedec_id);
        if (r == 0) {
            shellPrint(sh, "flash0: %s, jedec: 0x%06x\r\n", boot_flash_model_name_get(0), jedec_id);
        }
#if CONFIG_DUAL_FLASH
        r = boot_flash_jedec_id_get(1, &jedec_id);
        if (r == 0) {
            shellPrint(sh, "flash1: %s, jedec: 0x%06x\r\n", boot_flash_model_name_get(1), jedec_id);
        }
#endif

        struct flash_status_register *fl_status = boot_flash_status_register_get(0);
        if (fl_status) {
            shellPrint(sh, "startup status register: 0, 0x%04x, 0x%04x, 0x%04x\r\n",
                       fl_status->register_1, fl_status->register_2, fl_status->register_3);
        }
#if CONFIG_DUAL_FLASH
        fl_status = boot_flash_status_register_get(1);
        if (fl_status) {
            shellPrint(sh, "startup status register: 1, 0x%04x, 0x%04x, 0x%04x\r\n",
                       fl_status->register_1, fl_status->register_2, fl_status->register_3);
        }
#endif

        struct flash_status_register fl_sta;
        r = boot_flash_reg_get(0, 1, &fl_sta.register_1);
        r |= boot_flash_reg_get(0, 2, &fl_sta.register_2);
        r |= boot_flash_reg_get(0, 3, &fl_sta.register_3);
        if (r) {
            shellPrint(sh, "flash0 status register get failed\r\n");
            return -1;
        }
        shellPrint(sh, "current status register: 0, 0x%04x, 0x%04x, 0x%04x\r\n",
                   fl_sta.register_1, fl_sta.register_2, fl_sta.register_3);
#if CONFIG_DUAL_FLASH
        r = boot_flash_reg_get(1, 1, &fl_sta.register_1);
        r |= boot_flash_reg_get(1, 2, &fl_sta.register_2);
        r |= boot_flash_reg_get(1, 3, &fl_sta.register_3);
        if (r) {
            shellPrint(sh, "flash1 status register get failed\r\n");
            return -1;
        }
        shellPrint(sh, "current status register: 1, 0x%04x, 0x%04x, 0x%04x\r\n",
                   fl_sta.register_1, fl_sta.register_2, fl_sta.register_3);
#endif
        return 0;
    }

    shellPrint(sh, "Usage: info [reason|version|rawflash|sn|flash]\r\n");
    return -1;
}
SHELL_EXPORT_CMD(SHELL_CMD_PERMISSION(0) | SHELL_CMD_TYPE(SHELL_TYPE_CMD_MAIN) |
                     SHELL_CMD_DISABLE_RETURN,
                 info, boot_recovery_shell_info_command, info boot);

static bool boot_recovery_shell_is_flash_disk(const char *name)
{
    return strcmp(name, "NAND") == 0 || strcmp(name, "FLASH") == 0;
}

static int boot_recovery_shell_md5_command(int argc, char *argv[])
{
    Shell *sh = shellGetCurrent();
    char *path_cpy;
    char *disk_name = NULL;
    uint64_t addr = 0;
    uint64_t size = 0;
    boot_md5_context_t md5_ctx;
    uint8_t md5_out[BOOT_MD5_DIGEST_SIZE];
    char md5_str[33];

    if (argc < 2) {
        shellPrint(sh, "Usage: md5sum </RAW/NAND/addr/size>\r\n");
        return -1;
    }

    path_cpy = malloc(strlen(argv[1]) + 1u);
    if (path_cpy == NULL) {
        shellPrint(sh, "malloc failed\r\n");
        return -1;
    }
    strcpy(path_cpy, argv[1]);

    if (!boot_recovery_shell_raw_disk_access(argv[1]) ||
        boot_recovery_shell_raw_disk_get_info_by_path(path_cpy, &disk_name, &addr, &size) != 0 ||
        !boot_recovery_shell_is_flash_disk(disk_name)) {
        shellPrint(sh, "Usage: md5sum </RAW/NAND/addr/size>\r\n");
        free(path_cpy);
        return -1;
    }

    uint32_t flash_size = 0;
    if (boot_flash_size_get(&flash_size) != 0 || flash_size == 0u) {
        shellPrint(sh, "flash size get failed\r\n");
        free(path_cpy);
        return -1;
    }

    if (addr >= flash_size || size > (uint64_t)flash_size - addr) {
        shellPrint(sh,
                   "range 0x%llx+0x%llx exceeds flash size 0x%x (addr/size are hex)\r\n",
                   (unsigned long long)addr, (unsigned long long)size,
                   (unsigned int)flash_size);
        free(path_cpy);
        return -1;
    }

    boot_md5_init(&md5_ctx);

    uint64_t remaining = size;
    uint64_t offset = addr;
    while (remaining > 0) {
        uint32_t chunk = remaining > 4096 ? 4096 : (uint32_t)remaining;
        boot_md5_update(&md5_ctx, (const uint8_t *)(0x30000000UL + (uint32_t)offset), chunk);
        offset += chunk;
        remaining -= chunk;
        boot_watchdog_feed();
    }

    boot_md5_finish(&md5_ctx, md5_out);

    for (size_t i = 0; i < BOOT_MD5_DIGEST_SIZE; ++i) {
        sprintf(md5_str + (i * 2), "%02x", md5_out[i]);
    }
    md5_str[32] = '\0';
    shellPrint(sh, "%s %s\r\n", md5_str, argv[1]);

    free(path_cpy);
    return 0;
}
SHELL_EXPORT_CMD(SHELL_CMD_PERMISSION(0) | SHELL_CMD_TYPE(SHELL_TYPE_CMD_MAIN) |
                     SHELL_CMD_DISABLE_RETURN,
                 md5sum, boot_recovery_shell_md5_command, md5sum);

#ifdef CONFIG_BOOT_SHA256
/*
 * sha256sum </RAW/NAND/addr/size>
 *
 * 与 md5sum 对称的 flash 校验工具，HSU 硬件加速。addr/size 为 16 进制，
 * 用于把烧入后的 flash 内容跟打包 manifest 里的 sha256 对照。
 *
 * HSU SHA-256 引擎要求 SOURCE 32B 对齐，且 HSU DMA 通道能否直读 0x30000000
 * XIP 区在硬件文档里没明确，所以走 inram_malloc(32, ...) 申请 RAM 中转
 * 缓冲，每轮 memcpy 一段 flash → 缓冲再喂给 sha256_update。同步模式
 * (cb=NULL)：调试工具不需要 I/O 与 hash 重叠的吞吐。
 */
#define BOOT_RECOVERY_SHA256SUM_CHUNK_SIZE 4096u

static int boot_recovery_shell_sha256sum_command(int argc, char *argv[])
{
    Shell *sh = shellGetCurrent();
    char *path_cpy = NULL;
    char *disk_name = NULL;
    uint64_t addr = 0;
    uint64_t size = 0;
    uint32_t flash_size = 0;
    void *ctx = NULL;
    uint8_t *chunk = NULL;
    uint8_t digest[32];
    char digest_str[2 * 32 + 1];
    int rc = -1;

    if (argc < 2) {
        shellPrint(sh, "Usage: sha256sum </RAW/NAND/addr/size>\r\n");
        return -1;
    }

    path_cpy = malloc(strlen(argv[1]) + 1u);
    if (path_cpy == NULL) {
        shellPrint(sh, "malloc failed\r\n");
        return -1;
    }
    strcpy(path_cpy, argv[1]);

    if (!boot_recovery_shell_raw_disk_access(argv[1]) ||
        boot_recovery_shell_raw_disk_get_info_by_path(path_cpy, &disk_name, &addr, &size) != 0 ||
        !boot_recovery_shell_is_flash_disk(disk_name)) {
        shellPrint(sh, "Usage: sha256sum </RAW/NAND/addr/size>\r\n");
        goto out;
    }

    if (boot_flash_size_get(&flash_size) != 0 || flash_size == 0u) {
        shellPrint(sh, "flash size get failed\r\n");
        goto out;
    }

    if (addr >= flash_size || size > (uint64_t)flash_size - addr) {
        shellPrint(sh,
                   "range 0x%llx+0x%llx exceeds flash size 0x%x (addr/size are hex)\r\n",
                   (unsigned long long)addr, (unsigned long long)size,
                   (unsigned int)flash_size);
        goto out;
    }

    chunk = inram_malloc(32, BOOT_RECOVERY_SHA256SUM_CHUNK_SIZE);
    if (chunk == NULL) {
        shellPrint(sh, "sha256sum: inram_malloc(%u) failed\r\n",
                   (unsigned)BOOT_RECOVERY_SHA256SUM_CHUNK_SIZE);
        goto out;
    }

    ctx = sha256_init(NULL, NULL);
    if (ctx == NULL) {
        shellPrint(sh, "sha256sum: sha256_init failed\r\n");
        goto out;
    }

    if (sha256_start(ctx) != 0) {
        shellPrint(sh, "sha256sum: sha256_start failed\r\n");
        goto out;
    }

    uint64_t remaining = size;
    uint64_t offset = addr;
    while (remaining > 0) {
        uint32_t n = remaining > BOOT_RECOVERY_SHA256SUM_CHUNK_SIZE
                         ? BOOT_RECOVERY_SHA256SUM_CHUNK_SIZE
                         : (uint32_t)remaining;
        memcpy(chunk, (const uint8_t *)(0x30000000UL + (uint32_t)offset), n);
        if (sha256_update(ctx, chunk, n) != 0) {
            shellPrint(sh, "sha256sum: sha256_update failed\r\n");
            goto out;
        }
        offset += n;
        remaining -= n;
        boot_watchdog_feed();
    }

    if (sha256_final(ctx, digest) != 0) {
        shellPrint(sh, "sha256sum: sha256_final failed\r\n");
        goto out;
    }

    for (size_t i = 0; i < 32; ++i) {
        sprintf(digest_str + (i * 2), "%02x", digest[i]);
    }
    digest_str[64] = '\0';
    shellPrint(sh, "%s %s\r\n", digest_str, argv[1]);
    rc = 0;

out:
    if (ctx != NULL) {
        sha256_free(ctx);
    }
    if (chunk != NULL) {
        inram_free(chunk);
    }
    free(path_cpy);
    return rc;
}
SHELL_EXPORT_CMD(SHELL_CMD_PERMISSION(0) | SHELL_CMD_TYPE(SHELL_TYPE_CMD_MAIN) |
                     SHELL_CMD_DISABLE_RETURN,
                 sha256sum, boot_recovery_shell_sha256sum_command, sha256sum);
#endif

static void boot_recovery_shell_reboot_software(void)
{
    vTaskDelay(pdMS_TO_TICKS(200));
#if defined(CONFIG_SOC_VENUSA) && (CONFIG_SOC_VENUSA == 1)
    /* venusa 等价整片软复位：写 0xCAFE000A 到 AON SW_RESET */
    __HAL_PMU_AON_SOFTWARE_RESET_FULL_CHIP();
#else
    __HAL_PMU_WholeChip_RST_ENABLE();
#endif
}

static void boot_recovery_shell_reboot_hardware(void)
{
    vTaskDelay(pdMS_TO_TICKS(200));
    /* like POR — matches old boot */
    IP_AON_CTRL->REG_AON_SW_RESET.all = 0xCAFE000A;
}

static int boot_recovery_shell_reboot_command(int argc, char *argv[])
{
    Shell *sh = shellGetCurrent();

    shellPrint(sh, "reboot system...\r\n");
    vTaskDelay(pdMS_TO_TICKS(100));

    if (argc < 2 || boot_recovery_shell_arg_match(argv[1], "soft")) {
        boot_recovery_shell_reboot_software();
        return 0;
    }

    if (boot_recovery_shell_arg_match(argv[1], "hard")) {
        boot_recovery_shell_reboot_hardware();
        return 0;
    }

    shellPrint(sh, "Usage: reboot [soft|hard]\r\n");
    return -1;
}
SHELL_EXPORT_CMD(SHELL_CMD_PERMISSION(0) | SHELL_CMD_TYPE(SHELL_TYPE_CMD_MAIN) |
                     SHELL_CMD_DISABLE_RETURN,
                 reboot, boot_recovery_shell_reboot_command, reboot system);

static int boot_recovery_shell_recovery_command(int argc, char *argv[])
{
    Shell *sh = shellGetCurrent();

    if (argc != 2) {
        shellPrint(sh, "Usage: recovery [exit|soft|hard]\r\n");
        return -1;
    }

    if (boot_recovery_shell_arg_match(argv[1], "exit")) {
        int r = boot_recovery_clear();
        if (r != 0) {
            shellPrint(sh, "recovery exit failed, r = %d\r\n", r);
            return -1;
        }
        /* Recovery shell additionally drops the handshake retry marker;
         * otherwise the next soft reboot will re-enter second-stage and loop. */
        struct boot_info info;
        boot_info_store_get(&info);
        info.handshake_timeout = 0;
        boot_info_store_put(&info);
        (void)boot_info_store_flush();
        boot_handshake(false);
        shellPrint(sh, "recovery exit successfully\r\n");
        return 0;
    }

    if (boot_recovery_shell_arg_match(argv[1], "soft")) {
        struct boot_info info;
        boot_info_store_get(&info);
        info.recover_reason = RECOVER_REASON_SOFT_REQ;
        boot_info_store_put(&info);
        boot_recovery_software_enter();
        (void)boot_info_store_flush();
        shellPrint(sh, "recovery software enter successfully\r\n");
        return 0;
    }

    if (boot_recovery_shell_arg_match(argv[1], "hard")) {
        int r = boot_control_store_set_recovery(true);
        if (r != 0) {
            shellPrint(sh, "recovery hardware enter failed, r = %d\r\n", r);
            return -1;
        }
        shellPrint(sh, "recovery hardware enter successfully\r\n");
        return 0;
    }

    shellPrint(sh, "Usage: recovery [exit|soft|hard]\r\n");
    return -1;
}
SHELL_EXPORT_CMD(SHELL_CMD_PERMISSION(0) | SHELL_CMD_TYPE(SHELL_TYPE_CMD_MAIN) |
                     SHELL_CMD_DISABLE_RETURN,
                 recovery, boot_recovery_shell_recovery_command,
                 recovery [exit/soft/hard]);

#ifdef CONFIG_BOOT_RECOVERY_HANDSHAKE
static void conn_timer_callback(TimerHandle_t xTimer)
{
    struct boot_info info;
    boot_info_store_get(&info);

    xTimerStop(xTimer, 0);

    if (boot_handshake_is_ok()) {
        /* A successful recovery handshake clears the retry marker so the next
         * soft reboot returns to the normal boot path.
         */
        info.handshake_timeout = 0;
        boot_info_store_put(&info);
        (void)boot_info_store_flush();
        printf("boot handshake ok, nothing to do\n");
        return;
    }

    printf("boot handshake timeout\n");
    printf("ready to power off!\n");
    vTaskDelay(pdMS_TO_TICKS(20));

    IP_AON_IOMUX->REG_PAD_AON_GPIOB_03.all &= ~(0b1111 << 21);
    IP_AON_IOMUX->REG_PAD_AON_GPIOB_03.all |= (0b1010 << 21);
    vTaskDelay(pdMS_TO_TICKS(20));

    printf("ready to reboot!\n");
    info.recover_reason = RECOVER_REASON_AP_WDT_TIMEOUT;
    info.req = 1;
    info.handshake_timeout = 1;
    boot_info_store_put(&info);
    (void)boot_info_store_flush();

    vTaskDelay(pdMS_TO_TICKS(20));
    __HAL_PMU_WholeChip_RST_ENABLE();

    while (1) {
    }
}
#endif /* CONFIG_BOOT_RECOVERY_HANDSHAKE */

void boot_handshake_detect_init(void)
{
    struct boot_info info;
    boot_info_store_get(&info);

    boot_handshake_timeout_backup = info.handshake_timeout;
    if (info.recover_reason != RECOVER_REASON_AP_WDT_TIMEOUT &&
        info.handshake_timeout != 1) {
        return;
    }

#ifdef CONFIG_BOOT_RECOVERY_HANDSHAKE
    {
        TimerHandle_t timer;

        printf("boot enter by ap wdt timeout or handshake timeout, wait for 3 seconds\n");
        boot_need_handshake = 1;

        timer = xTimerCreate("conn-timer", pdMS_TO_TICKS(3 * 1000), pdFALSE, NULL,
                             conn_timer_callback);
        if (timer == NULL) {
            printf("main task: create timer failed\n");
            __builtin_trap();
            return;
        }

        xTimerStart(timer, 0);
    }
#else
    /* Recovery handshake gate disabled: keep the shell open without the
     * SN-as-password challenge and skip the auto-reboot path. Clear the
     * retry marker so subsequent `boot reason` reports do not stick at
     * handshake_timeout=1 forever. */
    info.handshake_timeout = 0;
    boot_info_store_put(&info);
    (void)boot_info_store_flush();
    printf("boot enter recovery (handshake disabled, staying in shell)\n");
#endif
}

#ifdef CONFIG_BOOT_SHA256
/*
 * sha256_bench [size_kb]
 *
 * Allocates `size_kb` of in-RAM memory (32-byte aligned for HSU DMA), fills
 * it with a deterministic pattern, runs the synchronous HSU SHA-256 path end
 * to end, and reports throughput.
 *
 * Sync mode is the right benchmark target here: it isolates HSU + DMA cost
 * from FreeRTOS scheduling, so the number reflects raw hardware throughput
 * minus DCache flush overhead. The async path's value is overlapping I/O
 * with hashing, which only matters when paired with a real disk reader.
 */
#define BOOT_RECOVERY_SHA256_BENCH_DEFAULT_KB  64u
#define BOOT_RECOVERY_SHA256_BENCH_MAX_KB      512u

static int boot_recovery_shell_sha256_bench_command(int argc, char *argv[])
{
    Shell *sh = shellGetCurrent();
    uint32_t size_kb = BOOT_RECOVERY_SHA256_BENCH_DEFAULT_KB;

    if (argc >= 2) {
        long parsed = strtol(argv[1], NULL, 0);
        if (parsed <= 0 || (uint32_t)parsed > BOOT_RECOVERY_SHA256_BENCH_MAX_KB) {
            shellPrint(sh, "Usage: sha256_bench [size_kb]   (1..%u, default %u)\r\n",
                       (unsigned)BOOT_RECOVERY_SHA256_BENCH_MAX_KB,
                       (unsigned)BOOT_RECOVERY_SHA256_BENCH_DEFAULT_KB);
            return -1;
        }
        size_kb = (uint32_t)parsed;
    }

    uint32_t size = size_kb * 1024u;
    /* HSU REG_SOURCE_ADDR requires 32-byte alignment (see sha256_update_internal). */
    uint8_t *buf = (uint8_t *)inram_malloc(32, size);
    if (buf == NULL) {
        shellPrint(sh, "sha256_bench: inram_malloc(%u) failed\r\n", (unsigned)size);
        return -1;
    }

    /* Deterministic-but-not-uniform pattern keeps the hash meaningful while
     * staying cheap to generate. */
    for (uint32_t i = 0; i < size; ++i) {
        buf[i] = (uint8_t)(i * 31u + 0xA5u);
    }

    void *ctx = sha256_init(NULL, NULL);
    if (ctx == NULL) {
        shellPrint(sh, "sha256_bench: sha256_init failed\r\n");
        inram_free(buf);
        return -1;
    }
    if (sha256_start(ctx) != 0) {
        shellPrint(sh, "sha256_bench: sha256_start failed\r\n");
        sha256_free(ctx);
        inram_free(buf);
        return -1;
    }

    TickType_t t0 = xTaskGetTickCount();
    int update_rc = sha256_update(ctx, buf, size);
    uint8_t digest[32];
    int final_rc = sha256_final(ctx, digest);
    TickType_t t1 = xTaskGetTickCount();

    sha256_free(ctx);
    inram_free(buf);

    if (update_rc != 0 || final_rc != 0) {
        shellPrint(sh, "sha256_bench: update_rc=%d final_rc=%d\r\n", update_rc, final_rc);
        return -1;
    }

    /* portTICK_PERIOD_MS is the ms-per-tick in FreeRTOS. */
    uint32_t elapsed_ms = (uint32_t)((t1 - t0) * portTICK_PERIOD_MS);
    /* Use *100 to keep one decimal of MB/s without dragging in floats. */
    uint32_t mb_per_s_x100 = elapsed_ms != 0u
                                 ? (uint32_t)(((uint64_t)size_kb * 1000u * 100u) /
                                              ((uint64_t)elapsed_ms * 1024u))
                                 : 0u;

    char digest_str[2 * 32 + 1];
    for (size_t i = 0; i < 32; ++i) {
        sprintf(digest_str + (i * 2), "%02x", digest[i]);
    }
    digest_str[64] = '\0';

    shellPrint(sh, "sha256_bench: %u KB in %u ms => %u.%02u MB/s\r\n",
               (unsigned)size_kb, (unsigned)elapsed_ms,
               (unsigned)(mb_per_s_x100 / 100u),
               (unsigned)(mb_per_s_x100 % 100u));
    shellPrint(sh, "sha256_bench: digest=%s\r\n", digest_str);
    return 0;
}
SHELL_EXPORT_CMD(SHELL_CMD_PERMISSION(0) | SHELL_CMD_TYPE(SHELL_TYPE_CMD_MAIN) |
                     SHELL_CMD_DISABLE_RETURN,
                 sha256_bench, boot_recovery_shell_sha256_bench_command,
                 sha256 hsu throughput benchmark);
#endif

/*
 * flash 命令组：寄存器读写、自动解锁开关、同步/异步擦除及状态查询。
 * 从原 shell_cmds.c 迁移而来，使 recovery ADB shell 可直接操作 flash。
 */
static int boot_recovery_shell_flash_regw(int argc, char *argv[])
{
    Shell *sh = shellGetCurrent();

    if (argc != 5) {
        shellPrint(sh, "Usage: regw <idx> <addr> <data> <mask>\r\n");
        return -1;
    }
    uint8_t idx = strtoul(argv[1], NULL, 16);
    uint32_t addr = strtoul(argv[2], NULL, 16);
    uint32_t data_in = strtoul(argv[3], NULL, 16);
    uint32_t data_mask = strtoul(argv[4], NULL, 16);
    uint32_t data_out = 0;

    int res = boot_flash_reg_set(idx, addr, data_in, data_mask, &data_out);
    if (res) {
        shellPrint(sh, "flash reg write failed, idx:%d, addr:0x%x, in:0x%x, mask:0x%x\r\n", idx, addr, data_in,
                   data_mask);
        return -1;
    }

    shellPrint(sh, "flash reg write successfully, idx:%d, addr:0x%x, in:0x%x, mask:0x%x, out:0x%x\r\n", idx, addr,
               data_in, data_mask, data_out);

    return 0;
}

static int boot_recovery_shell_flash_regr(int argc, char *argv[])
{
    Shell *sh = shellGetCurrent();

    if (argc != 3) {
        shellPrint(sh, "Usage: regr <idx> <addr>\r\n");
        return -1;
    }
    uint8_t idx = strtoul(argv[1], NULL, 16);
    uint32_t addr = strtoul(argv[2], NULL, 16);
    uint32_t data_out = 0;

    int res = boot_flash_reg_get(idx, addr, &data_out);
    if (res) {
        shellPrint(sh, "flash reg read failed, idx:%d, addr:0x%x\r\n", idx, addr);
        return -1;
    }

    shellPrint(sh, "idx:%d, addr:0x%x=out:0x%x\r\n", idx, addr, data_out);

    return 0;
}

static int boot_recovery_shell_flash_auto_unlock(int argc, char *argv[])
{
    Shell *sh = shellGetCurrent();

    if (argc != 2) {
        shellPrint(sh, "Usage: flash auto-unlock [on/off]\r\n");
        return -1;
    }

    if (boot_recovery_shell_arg_match(argv[1], "on")) {
        boot_flash_auto_unlock_mode_set(true);
    } else if (boot_recovery_shell_arg_match(argv[1], "off")) {
        boot_flash_auto_unlock_mode_set(false);
    } else {
        shellPrint(sh, "Usage: flash auto-unlock [on/off]\r\n");
        return -1;
    }

    return 0;
}

static SemaphoreHandle_t boot_recovery_shell_flash_erase_lock = NULL;
static uint32_t boot_recovery_shell_flash_erase_error = 0;
static uint32_t boot_recovery_shell_flash_erase_elapsed = 0;

static bool boot_recovery_shell_flash_erase_busy(void)
{
    if (boot_recovery_shell_flash_erase_lock == NULL) {
        return false;
    }
    if (xSemaphoreTake(boot_recovery_shell_flash_erase_lock, 0) == pdTRUE) {
        xSemaphoreGive(boot_recovery_shell_flash_erase_lock);
        return false;
    }

    return true;
}

static int boot_recovery_shell_flash_erase_low(uint32_t addr, uint32_t size)
{
    uint32_t protect_area = boot_flash_boot_lock_size_get(boot_protect_area_size_get());

    printf("flash erase start addr:0x%x, size:0x%x\r\n", addr, size);

    if (addr < protect_area && !boot_upgrade_mode_get()) {
        printf("flash erase not allowed, addr:0x%x, size:0x%x\r\n", addr, size);
        printf("run \"upgrade enter\" first to unlock boot area\r\n");
        return -1;
    }

    const int erase_size = 64 * 1024;
    int n = size / erase_size;
    int r = 0;
    for (int i = 0; i < n; i++) {
        r = boot_flash_erase((uint8_t *)(addr + 0x30000000 + i * erase_size), erase_size);
        if (r) {
            break;
        }
    }
    if (r == 0) {
        int remain = size % erase_size;
        if (remain) {
            r = boot_flash_erase((uint8_t *)(addr + 0x30000000 + n * erase_size), remain);
        }
    }

    return r;
}

static int boot_recovery_shell_flash_erase(int argc, char *argv[])
{
    int r;
    if (boot_recovery_shell_flash_erase_lock == NULL) {
        boot_recovery_shell_flash_erase_lock = xSemaphoreCreateMutex();
    }

    Shell *sh = shellGetCurrent();
    if (argc != 3) {
        shellPrint(sh, "Usage: flash erase <addr> <size>/<addr> all/ group <addr:size;addr:size;>\r\n");
        return -1;
    }

    shellPrint(sh, "flash erase, argv[1]: %s, argv[2]: %s\r\n", argv[1], argv[2]);

    uint32_t size;
    uint32_t addr;

    if (xSemaphoreTake(boot_recovery_shell_flash_erase_lock, 0) != pdTRUE) {
        printf("flash erase in progress\r\n");
        shellPrint(sh, "flash erase in progress\r\n");
        return -1;
    }

    boot_recovery_shell_flash_erase_error = 0;
    boot_recovery_shell_flash_erase_elapsed = 0;
    uint32_t start = xTaskGetTickCount();
    if (strncmp(argv[2], "all", 3) == 0) {
        boot_flash_size_get(&size);
        addr = strtoul(argv[1], NULL, 16);
        size -= addr;
        r = boot_recovery_shell_flash_erase_low(addr, size);
        if (r) {
            printf("flash erase failed, addr:0x%x, size:0x%x\r\n", addr, size);
            shellPrint(sh, "flash erase failed, addr:0x%x, size:0x%x\r\n", addr, size);
            goto exit;
        }
    } else if (strncmp(argv[1], "group", 5) == 0) {
        shellPrint(sh, "flash erase multiple request start, argv[2]: %s\r\n", argv[2]);
        char *p = argv[2];
        char *token;
        char *saveptr;

        token = strtok_r(p, ",", &saveptr);
        while (token) {
            char *saveptr2;
            char *addr_p = strtok_r(token, ":", &saveptr2);
            char *size_p = strtok_r(NULL, ":", &saveptr2);
            if (addr_p && size_p) {
                addr = strtoul(addr_p, NULL, 16);
                size = strtoul(size_p, NULL, 16);
                printf("flash erase start, addr:0x%x, size:0x%x\r\n", addr, size);
                shellPrint(sh, "flash erase start, addr:0x%x, size:0x%x\r\n", addr, size);
                r = boot_recovery_shell_flash_erase_low(addr, size);
                if (r) {
                    printf("flash erase failed, addr:0x%x, size:0x%x\r\n", addr, size);
                    shellPrint(sh, "flash erase failed, addr:0x%x, size:0x%x\r\n", addr, size);
                    goto exit;
                }
            }
            token = strtok_r(NULL, ",", &saveptr);
        }
    } else {
        addr = strtoul(argv[1], NULL, 16);
        size = strtoul(argv[2], NULL, 16);
        r = boot_recovery_shell_flash_erase_low(addr, size);
        if (r) {
            printf("flash erase failed, addr:0x%x, size:0x%x\r\n", addr, size);
            shellPrint(sh, "flash erase failed, addr:0x%x, size:0x%x\r\n", addr, size);
            goto exit;
        }
    }
exit:
    boot_recovery_shell_flash_erase_error = r;
    boot_recovery_shell_flash_erase_elapsed = xTaskGetTickCount() - start;
    printf("flash erase done, elapsed: %d ms, error: %d\r\n", boot_recovery_shell_flash_erase_elapsed,
           boot_recovery_shell_flash_erase_error);
    shellPrint(sh, "flash erase done, elapsed: %d ms, error: %d\r\n", boot_recovery_shell_flash_erase_elapsed,
               boot_recovery_shell_flash_erase_error);

    xSemaphoreGive(boot_recovery_shell_flash_erase_lock);

    return 0;
}

static int boot_recovery_shell_flash_erase_status(int argc, char *argv[])
{
    Shell *sh = shellGetCurrent();

    shellPrint(sh, "busy : %s\r\n", boot_recovery_shell_flash_erase_busy() ? "true" : "false");
    shellPrint(sh, "error: %d\r\n", boot_recovery_shell_flash_erase_error);
    shellPrint(sh, "cost : %d\r\n", boot_recovery_shell_flash_erase_elapsed);

    return 0;
}

static int boot_recovery_shell_flash_command(int argc, char *argv[])
{
    Shell *sh = shellGetCurrent();

    if (argc < 2) {
        shellPrint(sh, "Usage: flash [regw/regr/auto-unlock/erase/erase-status]\r\n");
        return -1;
    }

    if (boot_recovery_shell_arg_match(argv[1], "regw")) {
        return boot_recovery_shell_flash_regw(argc - 1, argv + 1);
    } else if (boot_recovery_shell_arg_match(argv[1], "regr")) {
        return boot_recovery_shell_flash_regr(argc - 1, argv + 1);
    } else if (boot_recovery_shell_arg_match(argv[1], "auto-unlock")) {
        return boot_recovery_shell_flash_auto_unlock(argc - 1, argv + 1);
    } else if (boot_recovery_shell_arg_match(argv[1], "erase")) {
        return boot_recovery_shell_flash_erase(argc - 1, argv + 1);
    } else if (boot_recovery_shell_arg_match(argv[1], "erase-status")) {
        return boot_recovery_shell_flash_erase_status(argc - 1, argv + 1);
    }

    shellPrint(sh, "Usage: flash [regw/regr/auto-unlock/erase/erase-status]\r\n");

    return -1;
}

SHELL_EXPORT_CMD(SHELL_CMD_PERMISSION(0) | SHELL_CMD_TYPE(SHELL_TYPE_CMD_MAIN) | SHELL_CMD_DISABLE_RETURN,
                 flash, boot_recovery_shell_flash_command, flash);

static void boot_recovery_shell_heaps(void)
{
    void heap_summary_info(void);
    heap_summary_info();
}
SHELL_EXPORT_CMD(SHELL_CMD_PERMISSION(0) | SHELL_CMD_TYPE(SHELL_TYPE_CMD_MAIN) | SHELL_CMD_DISABLE_RETURN, heaps,
                 boot_recovery_shell_heaps, heaps);

static void boot_recovery_shell_tasks(void)
{
    Shell *sh = shellGetCurrent();
    uint32_t tasks = uxTaskGetNumberOfTasks();
    TaskStatus_t *const items = pvPortMalloc(tasks * sizeof(TaskStatus_t));
    if (items) {
        uint32_t total = 0;
        tasks = uxTaskGetSystemState(items, tasks, &total);
        if (total > 0) {
            shellPrint(sh, "%20s %9s %9s %9s %18s %12s %9s\r\n"
                , "[TASK]", "[STA.]", "[PRIO.]", "[STK/B]", "[TOTAL]", "[CALL.]", "[PCT.%]");
            for (TaskStatus_t *stat = items; stat < &items[tasks]; stat++) {
                shellPrint(sh, "%9s@%p %9s %9d %9d %9d@%9p %12d %8d%%\r\n", stat->pcTaskName, stat->xHandle
                    , ((const char *[]){"RUN", "RDY", "BLK", "SUS", "DEL" })[stat->eCurrentState]
                    , (int)stat->uxCurrentPriority, (int)stat->usStackHighWaterMark * sizeof(StackType_t)
                    , (stat->pxEndOfStack - stat->pxStackBase)* sizeof(StackType_t), stat->pxStackBase
                    , (int)stat->ulRunTimeCounter, (int)(100.0f * stat->ulRunTimeCounter / total));
            }
        }
        vPortFree(items);
    }
}
SHELL_EXPORT_CMD(SHELL_CMD_PERMISSION(0) | SHELL_CMD_TYPE(SHELL_TYPE_CMD_MAIN) | SHELL_CMD_DISABLE_RETURN, tasks,
                 boot_recovery_shell_tasks, tasks);

#ifdef BOOT_RECOVERY_SHELL_CMDS_UNIT_TEST
void boot_recovery_shell_reset_state_for_test(void)
{
    boot_upgrade_mode = 0u;
    boot_handshake_ok = 0u;
    boot_need_handshake = 0u;
    boot_handshake_timeout_backup = 0u;
}
#endif
