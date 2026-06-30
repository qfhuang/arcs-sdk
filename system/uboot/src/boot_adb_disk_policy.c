#include "boot_adb_disk_policy.h"

#include "adb_sync_ext_disk.h"
#include "boot_config.h"
#include "boot_flash.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* Forward-declare drivers/lisa_sdmmc/port/arcs/sdmmc_init.h 中的 ops 接口，
 * 避免 boot 引入 SDK driver 路径——契约由对面文件保证。
 *
 * weak: BOOT standalone build 没有 link lisa_sdmmc driver，符号未定义时
 * 解析为 NULL，下面 register 前会 NULL-check 跳过。 */
struct sdmmc_runtime_ops {
    void (*yield)(void);
};
extern void sdmmc_set_runtime_ops(const struct sdmmc_runtime_ops *ops) __attribute__((weak));

extern bool boot_handshake_is_need(void);
extern bool boot_handshake_is_ok(void);
extern uint8_t boot_upgrade_mode_get(void);

static uint32_t boot_adb_disk_policy_protect_area_size(void)
{
    return boot_flash_boot_lock_size_get(boot_protect_area_size_get());
}

static bool boot_adb_disk_policy_is_flash_device(const char *name)
{
    if (name == NULL) {
        return false;
    }

    return strncmp(name, "NAND", 4) == 0 || strncmp(name, "FLASH", 5) == 0;
}

static bool boot_adb_disk_policy_can_access(const char *name, uint64_t addr, uint64_t size, bool write)
{
    (void)size;
    (void)write;

    if (name == NULL) {
        return false;
    }

    if (boot_handshake_is_need() && !boot_handshake_is_ok()) {
        return false;
    }

    if (!boot_adb_disk_policy_is_flash_device(name)) {
        return true;
    }

    if (addr < boot_adb_disk_policy_protect_area_size() && !boot_upgrade_mode_get()) {
        return false;
    }

    return true;
}

static int boot_adb_disk_policy_write_start(const char *name, uint64_t addr, uint64_t size)
{
    (void)size;

    if (!boot_adb_disk_policy_is_flash_device(name)) {
        return 0;
    }

    boot_flash_lock_clear();

    if (addr >= boot_adb_disk_policy_protect_area_size()) {
        boot_flash_lock_boot();
    }

    return 0;
}

static void boot_adb_disk_policy_write_done(const char *name, uint64_t addr, uint64_t size)
{
    (void)addr;
    (void)size;

    if (!boot_adb_disk_policy_is_flash_device(name)) {
        return;
    }

    boot_flash_lock_resume();
}

static const struct adb_sync_ext_disk_policy_ops boot_adb_disk_policy_ops = {
    .can_access = boot_adb_disk_policy_can_access,
    .write_start = boot_adb_disk_policy_write_start,
    .write_done = boot_adb_disk_policy_write_done,
};

/* yield 钩子：组件在长块 erase/write 中触发，转发到 boot 阶段的 wdt feed。
 * 组件本身不知道 boot_watchdog_feed 的存在；具体实现完全由这里注入。 */
extern int boot_watchdog_feed(void);

static void boot_adb_disk_yield(void)
{
    (void)boot_watchdog_feed();
}

static const struct adb_sync_ext_disk_runtime_ops boot_adb_disk_runtime_ops = {
    .yield = boot_adb_disk_yield,
};

/* sdmmc 驱动复用同一个 yield 转发（forward 到 boot_watchdog_feed）—
 * 它跟 adb_sync_ext_disk 的 yield 语义一致，只是面向另一个下游模块。 */
static const struct sdmmc_runtime_ops boot_adb_sdmmc_runtime_ops = {
    .yield = boot_adb_disk_yield,
};

void boot_adb_disk_policy_register(void)
{
    adb_sync_ext_disk_set_policy(&boot_adb_disk_policy_ops);
    adb_sync_ext_disk_set_runtime_ops(&boot_adb_disk_runtime_ops);
    /* sdmmc driver 仅在外层 SDK build 存在；BOOT standalone build 下 weak
     * 符号解析为 NULL，此处跳过注册。 */
    if (sdmmc_set_runtime_ops != NULL) {
        sdmmc_set_runtime_ops(&boot_adb_sdmmc_runtime_ops);
    }
}
