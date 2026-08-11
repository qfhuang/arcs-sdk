/*
 * Copyright (c) 2025, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef __LISTENAI_PA_MANAGER_H__
#define __LISTENAI_PA_MANAGER_H__

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif


/**
 * @brief PA 控制回调函数类型
 * @param onoff  1: 打开PA, 0: 关闭PA
 * @return 0: 成功, 其他值: 失败
 */
typedef int (*pa_ctrl_callback_t)(int onoff);

/**
 * @brief PA 管理器配置结构体
 */
typedef struct {
    /* 回调在 PA manager 互斥锁内执行，必须快速返回，且不得重入 PA manager API。 */
    pa_ctrl_callback_t ctrl_callback;
} pa_manager_config_t;

/**
 * @brief 初始化 PA 管理器
 * @param config  配置参数
 * @return 0: 成功, 其他值: 失败
 *
 * @note 必须在使用其他PA管理器功能前调用此函数
 * @note config中的ctrl_callback不能为NULL
 */
int pa_manager_init(const pa_manager_config_t *config);

/**
 * @brief 控制 PA 开关（带引用计数）
 * @param onoff     1: 打开PA, 0: 关闭PA
 * @param delay_ms  延时时间(毫秒)
 *                  0: 立即执行关闭动作
 *                  其他值: 延时指定毫秒数后执行关闭动作
 *                  仅对 onoff=0 生效；onoff=1 恒立即执行
 * @return 0: 成功, 其他值: 失败
 *
 * @note 引用计数机制：
 * - onoff=1 时增加引用计数，只在首次开启时真正打开PA
 * - onoff=0 时减少引用计数，只在计数为0时真正关闭PA
 * - 支持多个播放器实例同时使用PA，避免互相干扰
 * - 调用者需要确保每次ON调用都有对应的OFF调用
 *
 * @note acquire/release 语义是不对称的，调用方必须按下面的方式处理返回值：
 * - onoff=1 返回非 0：引用未被消费，调用方不能记为已持有，无需也不应再调用 OFF。
 * - onoff=0 一定消费一个引用（release 不会失败）；返回非 0 仅表示底层 PA 硬件操作
 *   失败，此时 pa_manager_get_state() 仍为 1，下一轮 ON/OFF 会重试关闭。调用方必须
 *   无条件放弃自己的持有标记，否则该引用将永久泄漏，PA 再也无法关闭。
 *
 * @example
 * // 立即打开PA（引用计数+1）
 * pa_manager_control(1, 0);
 *
 * // 延时500毫秒后关闭PA（引用计数-1，只在计数为0时真正关闭）
 * pa_manager_control(0, 500);
 */
int pa_manager_control(int onoff, uint32_t delay_ms);

/**
 * @brief Seek 前临时关闭 PA，但不改变播放实例持有的引用
 * @return 0: 成功或已经处于门控状态, 其他值: PA 硬件关闭失败
 */
int pa_manager_seek_gate_begin(void);

/**
 * @brief Seek 后解除 PA 门控
 * @return 0: 成功、无需恢复或已经解除, 其他值: PA 硬件开启失败
 *
 * @note 仅当仍有 PA 引用时才重新开启。开启失败时保留门控状态，允许调用方重试。
 */
int pa_manager_seek_gate_resume(void);

/**
 * @brief 获取当前 PA 状态
 * @return 1: PA已打开, 0: PA已关闭
 */
int pa_manager_get_state(void);

/**
 * @brief 获取当前 PA 引用计数
 * @return 引用计数值（有多少个实例正在使用PA）
 */
int pa_manager_get_ref_count(void);

/**
 * @brief 反初始化 PA 管理器
 * @note 释放PA管理器占用的资源
 * @note 仅用于系统停机或测试清理；调用方必须保证没有并发 control/get/callback。
 */
void pa_manager_deinit(void);

#ifdef __cplusplus
}
#endif

#endif
