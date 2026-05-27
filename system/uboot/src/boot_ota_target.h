#ifndef __BOOT_OTA_TARGET_H__
#define __BOOT_OTA_TARGET_H__

/*
 * OTA 写入目标抽象层
 *
 * 屏蔽 NOR Flash / SD raw 之间的差异，让 boot_ota.c 只面向统一接口。
 * 新增目标类型时只需在 boot_ota_target.c 的 dispatcher 增加一个分支
 * 并实现对应 backend，无需改动 boot_ota.c 主流程。
 */

#include <stdint.h>

#include "boot_ota.h"

/* manifest 解析期校验 (target_kind, addr, size)；返回 0 合法，<0 非法 */
int boot_ota_target_validate(ota_target_kind_t kind, uint32_t addr, uint32_t size);

/* 准备写入：NOR 等价于擦除目标区域，SDRAW 复位 backend 内部累积状态。仅 APPLY 模式调用 */
int boot_ota_target_erase(const ota_file_t *file, uint32_t size);

/* 写入 size 字节到 file->part_base + offset */
int boot_ota_target_write(const ota_file_t *file, uint32_t offset,
                          const uint8_t *data, uint32_t size);

/* 读取 size 字节，用于 APPLY 前的"目标已是预期内容、可跳过"MD5 比对 */
int boot_ota_target_read(const ota_file_t *file, uint32_t offset,
                         uint8_t *dst, uint32_t size);

/* 文件写完通知 backend：SDRAW 借此刷出末尾不足整 sector 的残余，NOR 上 no-op */
int boot_ota_target_finish(const ota_file_t *file);

#endif /* __BOOT_OTA_TARGET_H__ */
