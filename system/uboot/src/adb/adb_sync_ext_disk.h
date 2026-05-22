#ifndef __ADB_SYNC_EXT_DISK_H__
#define __ADB_SYNC_EXT_DISK_H__

#include <stdbool.h>
#include <stdint.h>

#ifndef ADB_SYNC_EXT_MOUNT_POINT
#define ADB_SYNC_EXT_MOUNT_POINT "/RAW/"
#endif

enum {
    ADB_SYNC_EXT_ERR_NONE = 0,
    ADB_SYNC_EXT_ERR_UNKNOWN,
    ADB_SYNC_EXT_ERR_NOMEM,
    ADB_SYNC_EXT_ERR_INVALID_PARAM,
    ADB_SYNC_EXT_ERR_INVALID_PATH,
    ADB_SYNC_EXT_ERR_INVALID_ADDR,
    ADB_SYNC_EXT_ERR_INVALID_SIZE,
    ADB_SYNC_EXT_ERR_DISK_ACCESS_DENIED,

    ADB_SYNC_EXT_ERR_DISK_INIT_FAILED,
    ADB_SYNC_EXT_ERR_DISK_WRITE,
    ADB_SYNC_EXT_ERR_DISK_READ,
};

struct adb_sync_ext_disk_ctx {
    const char *name;
    uint64_t start_addr;
    uint64_t transferred_size;
    uint64_t erased_size;
    uint64_t curr_sec;
    uint32_t sec_size;
    uint32_t buf_idx;
    uint32_t buf_size;
    uint32_t flash_erase_size;
    uint32_t direct_flash_begin_tick;
    uint32_t direct_flash_erase_ticks;
    uint32_t direct_flash_write_ticks;
    bool direct_flash;
    bool direct_flash_session_active;
    bool buf_from_large_chunk;
    bool buf_from_psram;
    uint8_t *buf;
};

struct adb_sync_raw_flash_stats {
    uint64_t bytes;
    uint32_t total_ms;
    uint32_t erase_ms;
    uint32_t write_ms;
};

/* Policy injection: callers (boot/recovery) install a vtable to gate
 * (name, addr, size, write) tuples ADB sync may touch and to receive
 * write lifecycle hooks. NULL ops or NULL members fall back to defaults:
 * can_access -> true, write_start -> 0, write_done -> no-op.
 *
 * Implementation comes from the linked ADB sync backend (e.g.
 * components/cherryusb-appclass/adb/adb_sync_ext_disk.c). The mirror
 * here keeps boot_adb_disk_policy.c compilable independent of which
 * backend ends up on the link line.
 *
 * Lifetime / threading contract:
 *   - The pointer is stored as-is (no deep copy). The pointee MUST outlive
 *     every ADB sync transfer that may consult the policy — typically a
 *     `static const` object with program lifetime.
 *   - Intended to be called once from a single-threaded init path before
 *     ADB sync starts serving (see boot_adb_runtime_start() for the boot
 *     side). There is no internal locking; do not race set_policy() with
 *     in-flight transfers, and do not swap or NULL-out ops while a
 *     transfer is mid-flight. */
struct adb_sync_ext_disk_policy_ops {
    bool (*can_access)(const char *name, uint64_t addr, uint64_t size, bool write);
    int (*write_start)(const char *name, uint64_t addr, uint64_t size);
    void (*write_done)(const char *name, uint64_t addr, uint64_t size);
};

void adb_sync_ext_disk_set_policy(const struct adb_sync_ext_disk_policy_ops *ops);

/*
 * 长操作协作 hooks（与 policy_ops 正交）。Mirror 自 components/.../adb 内
 * 的同名定义；boot 阶段的 caller 通过 boot_adb_disk_policy 注册具体实现
 * （yield -> boot_watchdog_feed），让 adb_sync_ext_disk 在长块 erase/write
 * 期间能协作喂狗，而 adb_sync_ext_disk 本身不需要知道 wdt 是什么。
 */
struct adb_sync_ext_disk_runtime_ops {
    void (*yield)(void);
};

void adb_sync_ext_disk_set_runtime_ops(const struct adb_sync_ext_disk_runtime_ops *ops);

int adb_sync_ext_disk_ctx_init(const char *name,
                               uint64_t start_addr,
                               uint64_t size,
                               bool write,
                               struct adb_sync_ext_disk_ctx **out_ctx);
void adb_sync_ext_disk_ctx_free(struct adb_sync_ext_disk_ctx *ctx);
int adb_sync_ext_disk_write(struct adb_sync_ext_disk_ctx *ctx, const uint8_t *data, uint32_t len);
bool adb_sync_is_ext_disk_access(const char *path);
int adb_sync_ext_disk_get_info_by_path(char *path, char **name, uint64_t *addr, uint64_t *size);
int adb_sync_ext_disk_read(struct adb_sync_ext_disk_ctx *ctx, uint8_t *data, uint32_t len);
void adb_sync_ext_disk_write_start(const char *name, uint64_t addr, uint64_t size);
void adb_sync_ext_disk_write_end(const char *name, uint64_t addr, uint64_t size);
void adb_sync_raw_flash_stats_get(struct adb_sync_raw_flash_stats *stats);

#endif
