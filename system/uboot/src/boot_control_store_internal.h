#ifndef __BOOT_CONTROL_STORE_INTERNAL_H__
#define __BOOT_CONTROL_STORE_INTERNAL_H__

/*
 * boot_info_backend_flash 通过这些 hook 复用 boot_control_store_*flash.c
 * 的 s_store cache，避免重复一份 cache + I/O 代码。
 * boot 侧和 app 侧 .c 都导出同名符号，按链接选其一。
 * 调用方需自行 serialize（与 boot_control_store 公共 API 同契约）。
 */

#include <stdbool.h>
#include <stdint.h>

/* Lazy-load s_store from flash if not already loaded.
 *  Returns 0 on success (or "already loaded"), -1 on flash read failure.
 *  Safe to call repeatedly — does I/O only on first call.
 */
int boot_control_store_internal_ensure_loaded(void);

/* Pack the boot_info 32-bit raw view from the s_store cache fields
 * (recovery + flags + reboot_cnt). Returns 0 if no sector has been
 * loaded yet (matches AON post-POR semantics).
 */
uint32_t boot_control_store_internal_get_boot_info_raw(void);

/* Unpack the boot_info 32-bit raw value into the s_store cache fields
 * and mark the cache dirty. The actual sector write happens on
 * boot_control_store_internal_flush().
 */
void boot_control_store_internal_put_boot_info_raw(uint32_t raw);

/* Synchronously persist s_store if dirty. No-op if not dirty.
 *  Returns 0 on success, -1 on flash write failure.
 */
int boot_control_store_internal_flush(void);

/* Report whether the s_store cache has put_raw changes not yet flushed.
 */
bool boot_control_store_internal_is_dirty(void);

#endif /* __BOOT_CONTROL_STORE_INTERNAL_H__ */
