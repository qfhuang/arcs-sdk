#ifndef __BOOT_INFO_STORE_H__
#define __BOOT_INFO_STORE_H__

/*
 * boot_info backing store 抽象。原本直接挂 REG_AON_DIG_RSVD4，但 CONFIG_PM
 * dual-core deep sleep 时 PM 核会劫持 RSVD4 装唤醒入口，resume 后 boot_info
 * 被破坏。这层抽象允许接入 PM-safe 后端（如 flash backend），同时保留 AON
 * fallback。
 *
 * 契约：get/put 操作内存视图；flush 同步持久化（AON 是 no-op；禁止 IRQ
 * context 调）。所有 reboot 触发前都必须 flush，否则 cache 修改丢失。
 */

#include <stdbool.h>
#include <stdint.h>

/* struct boot_info 在 boot_config.h，仅 typed accessor 用，前向声明避开依赖 */
struct boot_info;

#ifdef __cplusplus
extern "C" {
#endif

/* Load the backing store into the cache. Safe to call multiple times. */
void boot_info_store_init(void);

/* Read the raw 32-bit boot_info value. */
uint32_t boot_info_store_get_raw(void);

/* Write the raw 32-bit boot_info value. AON writes RSVD4 immediately;
 * cached backends mark the cache dirty and persist at flush(). */
void boot_info_store_put_raw(uint32_t raw);

/* Typed accessors. Equivalent to get_raw/put_raw + struct cast. */
void boot_info_store_get(struct boot_info *out);
void boot_info_store_put(const struct boot_info *in);

/* Synchronously persist any pending changes.
 * Returns 0 on success or backend-specific negative errno on failure.
 * MUST NOT be called from IRQ / exception context.
 * AON backend always returns 0 without I/O. */
int boot_info_store_flush(void);

/* Report whether the backend has unpersisted changes.
 * Always false for AON. */
bool boot_info_store_is_dirty(void);

#ifdef __cplusplus
}
#endif

#endif /* __BOOT_INFO_STORE_H__ */
