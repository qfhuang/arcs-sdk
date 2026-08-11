/*
 * Copyright (c) 2025, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#define TAG "PA_MGR"

#include "pa_manager.h"

#include <stdbool.h>

#include "lisa_log.h"
#include "lisa_mem.h"
#include "lisa_mutex.h"
#include "lisa_time.h"
#include "lisa_timer.h"

typedef struct {
    pa_ctrl_callback_t ctrl_callback; /* PA控制回调函数 */
    lisa_timer_t *timer;              /* 延时定时器 */
    lisa_mutex_t *mutex;              /* 互斥锁 */
    int current_state;                /* 当前PA状态: 1=ON, 0=OFF */
    bool delayed_off_pending;         /* 延迟关闭仍属于当前状态 */
    uint32_t delayed_off_issued_ms;   /* 使用无符号差值处理 32 位 tick 回绕 */
    uint32_t delayed_off_delay_ms;
    int ref_count; /* 引用计数: 记录有多少实例正在使用PA */
    bool seek_gated; /* Seek 期间临时关闭硬件，不改变引用所有权 */
} pa_manager_t;

static pa_manager_t *s_pa_mgr = NULL;

/**
 * @brief 定时器超时回调函数
 *
 * timer stop 只是异步命令，失败或回调已经在途时，旧回调仍可能到达。回调必须和
 * pa_manager_control 使用同一把锁，并重新确认当前仍无人使用 PA。deadline 用于区分
 * “旧回调已经在途、期间又安排了新一轮延迟关闭”的情况，避免旧回调提前消费新请求。
 */
static void pa_timer_callback(lisa_timer_t *timer)
{
    uint32_t now_ms;
    uint32_t elapsed_ms;

    if (!s_pa_mgr || !timer) {
        return;
    }

    lisa_mutex_lock(s_pa_mgr->mutex, LISA_OS_WAIT_FOREVER);
    now_ms = (uint32_t)lisa_os_get_tick_ms();
    elapsed_ms = now_ms - s_pa_mgr->delayed_off_issued_ms;
    if (!s_pa_mgr->delayed_off_pending || s_pa_mgr->ref_count != 0 || elapsed_ms < s_pa_mgr->delayed_off_delay_ms) {
        LISA_LOGW(TAG, "skip stale delayed PA OFF (pending=%d, ref_count=%d, elapsed=%u, delay=%u)",
                  s_pa_mgr->delayed_off_pending, s_pa_mgr->ref_count, elapsed_ms, s_pa_mgr->delayed_off_delay_ms);
        lisa_mutex_unlock(s_pa_mgr->mutex);
        return;
    }

    s_pa_mgr->delayed_off_pending = false;
    if (s_pa_mgr->current_state == 1 && s_pa_mgr->ctrl_callback) {
        int ret = s_pa_mgr->ctrl_callback(0);
        if (ret == 0) {
            s_pa_mgr->current_state = 0;
            LISA_LOGI(TAG, "PA OFF (delayed)");
        } else {
            LISA_LOGE(TAG, "delayed PA OFF control failed: %d", ret);
        }
    }
    lisa_mutex_unlock(s_pa_mgr->mutex);
}

static int pa_timer_stop_locked(const char *operation)
{
    int ret = lisa_timer_stop(s_pa_mgr->timer);

    if (ret != LISA_OK) {
        LISA_LOGW(TAG, "%s: timer stop failed (ref_count=%d, pending=%d)", operation, s_pa_mgr->ref_count,
                  s_pa_mgr->delayed_off_pending);
    }
    return ret;
}

static int pa_close_immediately_locked(const char *reason)
{
    if (s_pa_mgr->ref_count != 0 || s_pa_mgr->current_state == 0) {
        return 0;
    }
    if (s_pa_mgr->ctrl_callback == NULL) {
        return -1;
    }

    int ret = s_pa_mgr->ctrl_callback(0);
    if (ret == 0) {
        s_pa_mgr->current_state = 0;
        LISA_LOGI(TAG, "PA turned OFF (%s)", reason);
    } else {
        LISA_LOGE(TAG, "PA OFF control failed (%s): %d", reason, ret);
    }
    return ret;
}

static int pa_schedule_delayed_off_locked(uint32_t delay_ms)
{
    int ret;

    s_pa_mgr->delayed_off_pending = true;
    s_pa_mgr->delayed_off_issued_ms = (uint32_t)lisa_os_get_tick_ms();
    s_pa_mgr->delayed_off_delay_ms = delay_ms;

    ret = pa_timer_stop_locked("schedule delayed PA OFF");
    if (ret == LISA_OK) {
        ret = lisa_timer_change_period(s_pa_mgr->timer, delay_ms);
        if (ret != LISA_OK) {
            LISA_LOGW(TAG,
                      "schedule delayed PA OFF: timer change failed "
                      "(ref_count=%d, pending=%d)",
                      s_pa_mgr->ref_count, s_pa_mgr->delayed_off_pending);
        }
    }
    if (ret == LISA_OK) {
        ret = lisa_timer_start(s_pa_mgr->timer);
        if (ret != LISA_OK) {
            LISA_LOGW(TAG,
                      "schedule delayed PA OFF: timer start failed "
                      "(ref_count=%d, pending=%d)",
                      s_pa_mgr->ref_count, s_pa_mgr->delayed_off_pending);
        }
    }
    if (ret == LISA_OK) {
        LISA_LOGI(TAG, "PA will turn OFF after %u ms (last instance)", delay_ms);
        return 0;
    }

    /* 任一 timer 命令失败后，可能仍有命令/回调在途。先作废请求，再在锁内确认无人
     * 使用后立即关闭；迟到回调只能命中 stale 门禁。 */
    s_pa_mgr->delayed_off_pending = false;
    LISA_LOGW(TAG, "delayed PA OFF scheduling failed, falling back to immediate OFF");
    return pa_close_immediately_locked("timer fallback");
}

/**
 * @brief 初始化 PA 管理器
 */
int pa_manager_init(const pa_manager_config_t *config)
{
    if (!config || !config->ctrl_callback) {
        LISA_LOGE(TAG, "Invalid config or callback is NULL");
        return -1;
    }

    if (s_pa_mgr) {
        LISA_LOGW(TAG, "PA manager already initialized");
        return 0;
    }

    /* 分配内存 */
    s_pa_mgr = (pa_manager_t *)lisa_mem_alloc(sizeof(pa_manager_t));
    if (!s_pa_mgr) {
        LISA_LOGE(TAG, "Failed to allocate memory");
        return -2;
    }

    /* 初始化配置 */
    s_pa_mgr->ctrl_callback = config->ctrl_callback;
    s_pa_mgr->current_state = 0; /* 初始状态为关闭 */
    s_pa_mgr->delayed_off_pending = false;
    s_pa_mgr->delayed_off_issued_ms = 0U;
    s_pa_mgr->delayed_off_delay_ms = 0U;
    s_pa_mgr->ref_count = 0; /* 初始引用计数为0 */
    s_pa_mgr->seek_gated = false;

    /* 创建互斥锁 */
    s_pa_mgr->mutex = lisa_mutex_create();
    if (!s_pa_mgr->mutex) {
        LISA_LOGE(TAG, "Failed to create mutex");
        lisa_mem_free(s_pa_mgr);
        s_pa_mgr = NULL;
        return -3;
    }

    /* 创建定时器（使用默认周期1000ms，实际使用时会动态修改） */
    s_pa_mgr->timer = lisa_timer_create(1000, pa_timer_callback, s_pa_mgr);
    if (!s_pa_mgr->timer) {
        LISA_LOGE(TAG, "Failed to create timer");
        lisa_mutex_delete(s_pa_mgr->mutex);
        lisa_mem_free(s_pa_mgr);
        s_pa_mgr = NULL;
        return -4;
    }

    LISA_LOGI(TAG, "PA manager initialized successfully");
    return 0;
}

/**
 * @brief 控制 PA 开关（带引用计数）
 * @param onoff 1=开启, 0=关闭
 * @param delay_ms 延时时间（毫秒），0表示立即执行
 * @return 0成功，其他失败
 *
 * @note 引用计数机制：
 * - onoff=1 时增加引用计数，只在首次开启时真正打开PA
 * - onoff=0 时减少引用计数，只在计数为0时真正关闭PA
 * - 这样可以支持多个播放器实例同时使用PA，避免互相干扰
 */
int pa_manager_control(int onoff, uint32_t delay_ms)
{
    if (!s_pa_mgr) {
        LISA_LOGE(TAG, "PA manager not initialized");
        return -1;
    }

    lisa_mutex_lock(s_pa_mgr->mutex, LISA_OS_WAIT_FOREVER);

    if (onoff) {
        int previous_ref_count = s_pa_mgr->ref_count;
        bool cancel_delayed_off = s_pa_mgr->delayed_off_pending;

        /* 先作废旧请求，再尝试取消 timer。即使 stop 失败，迟到回调也不能关 PA。 */
        s_pa_mgr->delayed_off_pending = false;
        s_pa_mgr->ref_count++;
        LISA_LOGI(TAG, "PA ON request (ref_count: %d->%d, caller:0x%x)", previous_ref_count, s_pa_mgr->ref_count,
                  __builtin_return_address(0));
        if (cancel_delayed_off) {
            (void)pa_timer_stop_locked("PA ON");
        }

        /* 只在首次开启时真正打开PA */
        if (s_pa_mgr->ref_count == 1 && s_pa_mgr->current_state != 1 &&
            !s_pa_mgr->seek_gated) {
            int ret = s_pa_mgr->ctrl_callback != NULL ? s_pa_mgr->ctrl_callback(1) : -1;

            if (ret == 0) {
                s_pa_mgr->current_state = 1;
                LISA_LOGI(TAG, "PA turned ON (first instance)");
            } else {
                LISA_LOGE(TAG, "PA ON control failed: %d", ret);
                s_pa_mgr->ref_count--;
                lisa_mutex_unlock(s_pa_mgr->mutex);
                return ret;
            }
        } else {
            LISA_LOGD(TAG, "PA already ON, skip hardware control");
        }
    } else {
        int previous_ref_count = s_pa_mgr->ref_count;
        int ret = 0;

        if (s_pa_mgr->ref_count > 0) {
            s_pa_mgr->ref_count--;
        } else {
            LISA_LOGW(TAG, "PA OFF request but ref_count already 0 (caller:0x%x)", __builtin_return_address(0));
        }
        LISA_LOGI(TAG, "PA OFF request (ref_count: %d->%d, caller:0x%x)", previous_ref_count, s_pa_mgr->ref_count,
                  __builtin_return_address(0));

        if (s_pa_mgr->ref_count == 0) {
            if (s_pa_mgr->seek_gated) {
                s_pa_mgr->seek_gated = false;
                LISA_LOGI(TAG, "Seek PA gate cleared by final release");
            }
            if (delay_ms == 0) {
                s_pa_mgr->delayed_off_pending = false;
                (void)pa_timer_stop_locked("immediate PA OFF");
                ret = pa_close_immediately_locked("last instance, immediate");
            } else {
                ret = pa_schedule_delayed_off_locked(delay_ms);
            }
        } else {
            LISA_LOGD(TAG, "PA still used by %d instance(s), skip hardware control", s_pa_mgr->ref_count);
        }
        /* release 语义：引用一定归还，不因硬件失败回滚。硬件失败只通过返回值上报，
         * current_state 保持为 1，下一轮 ON/OFF 会自动重试关闭。若在这里把引用退回去，
         * 那些所有权标记随调用返回即消失的调用方（如 video port / shell）就再也无法归还，
         * ref_count 将永久不为 0，PA 再也关不掉。 */
        if (ret != 0) {
            lisa_mutex_unlock(s_pa_mgr->mutex);
            return ret;
        }
    }

    lisa_mutex_unlock(s_pa_mgr->mutex);
    return 0;
}

int pa_manager_seek_gate_begin(void)
{
    int ret = 0;

    if (!s_pa_mgr) {
        LISA_LOGE(TAG, "PA manager not initialized");
        return -1;
    }

    lisa_mutex_lock(s_pa_mgr->mutex, LISA_OS_WAIT_FOREVER);
    if (s_pa_mgr->seek_gated) {
        lisa_mutex_unlock(s_pa_mgr->mutex);
        return 0;
    }

    if (s_pa_mgr->current_state == 1) {
        ret = s_pa_mgr->ctrl_callback != NULL ? s_pa_mgr->ctrl_callback(0) : -1;
        if (ret != 0) {
            LISA_LOGE(TAG, "Seek gate PA OFF failed: %d", ret);
            lisa_mutex_unlock(s_pa_mgr->mutex);
            return ret;
        }
        s_pa_mgr->current_state = 0;
        LISA_LOGI(TAG, "PA gated OFF for Seek (ref_count=%d)", s_pa_mgr->ref_count);
    }

    s_pa_mgr->seek_gated = true;
    lisa_mutex_unlock(s_pa_mgr->mutex);
    return 0;
}

int pa_manager_seek_gate_resume(void)
{
    int ret = 0;

    if (!s_pa_mgr) {
        LISA_LOGE(TAG, "PA manager not initialized");
        return -1;
    }

    lisa_mutex_lock(s_pa_mgr->mutex, LISA_OS_WAIT_FOREVER);
    if (!s_pa_mgr->seek_gated) {
        lisa_mutex_unlock(s_pa_mgr->mutex);
        return 0;
    }

    if (s_pa_mgr->ref_count > 0 && s_pa_mgr->current_state != 1) {
        ret = s_pa_mgr->ctrl_callback != NULL ? s_pa_mgr->ctrl_callback(1) : -1;
        if (ret != 0) {
            LISA_LOGE(TAG, "Seek gate PA resume failed: %d", ret);
            lisa_mutex_unlock(s_pa_mgr->mutex);
            return ret;
        }
        s_pa_mgr->current_state = 1;
        LISA_LOGI(TAG, "PA resumed after Seek (ref_count=%d)", s_pa_mgr->ref_count);
    }

    s_pa_mgr->seek_gated = false;
    lisa_mutex_unlock(s_pa_mgr->mutex);
    return 0;
}

/**
 * @brief 获取当前 PA 状态
 */
int pa_manager_get_state(void)
{
    if (!s_pa_mgr) {
        return 0;
    }

    int state;
    lisa_mutex_lock(s_pa_mgr->mutex, LISA_OS_WAIT_FOREVER);
    state = s_pa_mgr->current_state;
    lisa_mutex_unlock(s_pa_mgr->mutex);

    return state;
}

/**
 * @brief 获取当前 PA 引用计数
 * @return 引用计数值
 */
int pa_manager_get_ref_count(void)
{
    if (!s_pa_mgr) {
        return 0;
    }

    int count;
    lisa_mutex_lock(s_pa_mgr->mutex, LISA_OS_WAIT_FOREVER);
    count = s_pa_mgr->ref_count;
    lisa_mutex_unlock(s_pa_mgr->mutex);

    return count;
}

/**
 * @brief 反初始化 PA 管理器
 * @note 仅用于系统停机或测试清理；调用方必须保证没有并发 control/get/callback。
 */
void pa_manager_deinit(void)
{
    if (!s_pa_mgr) {
        return;
    }

    /* 停止并销毁定时器 */
    if (s_pa_mgr->timer) {
        s_pa_mgr->delayed_off_pending = false;
        (void)lisa_timer_stop(s_pa_mgr->timer);
        (void)lisa_timer_delete(s_pa_mgr->timer);
    }

    /* 销毁互斥锁 */
    if (s_pa_mgr->mutex) {
        lisa_mutex_delete(s_pa_mgr->mutex);
    }

    /* 释放内存 */
    lisa_mem_free(s_pa_mgr);
    s_pa_mgr = NULL;

    LISA_LOGI(TAG, "PA manager deinitialized");
}
