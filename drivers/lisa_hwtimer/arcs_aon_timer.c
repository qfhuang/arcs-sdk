/*
 * Copyright (c) 2025, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file arcs_aon_timer.c
 * @brief AON Timer 适配 LISA硬件定时器驱动框架
 */

#include "lisa_hwtimer.h"
#include "ClockManager.h"
#include "Driver_AON_TIMER.h"
#include <string.h>
#include <lisa_mutex.h>

#if CONFIG_LISA_PM
#include "lisa_pm.h"
#include "pm.h"
#include "vrtc.h"
#endif

#define LOG_TAG "arcs_aon_timer"
#include <lisa_log.h>

#define DEVICE_LOCK(priv)                                                                                              \
    do {                                                                                                               \
        if (priv->mutex) {                                                                                             \
            lisa_mutex_lock(priv->mutex, LISA_OS_WAIT_FOREVER);                                                        \
        }                                                                                                              \
    } while (0)

#define DEVICE_UNLOCK(priv)                                                                                            \
    do {                                                                                                               \
        if (priv->mutex) {                                                                                             \
            lisa_mutex_unlock(priv->mutex);                                                                            \
        }                                                                                                              \
    } while (0)

/* XO32K 是外部32K晶振，固定频率 */
#define AON_TIMER_CLK_XO32K 32768

#if CONFIG_LISA_PM
#define AON_TIMER_WAKEUP_CHANNEL_COUNT 1U
#define AON_TIMER_US_PER_SECOND        1000000ULL
#define AON_TIMER_US_PER_MS            1000ULL
#endif

/* AON Timer 私有数据结构 */
typedef struct {
    void *aon_timer_handler;
    lisa_hwtimer_callback_t callback;
    void *user_data;
    uint32_t frequency_hz;  /* 当前设置的频率 */
    bool is_running;
#if CONFIG_LISA_PM
    uint32_t count;
    uint32_t period_us;
    uint64_t deadline_us;
    lisa_hwtimer_mode_t mode;
    bool wakeup_configured;
    bool wakeup_enabled;
#endif
    lisa_mutex_t *mutex;    /* 互斥锁 */
} arcs_aon_timer_priv_data_t;

/* 静态实例数据 */
static arcs_aon_timer_priv_data_t arcs_aon_timer_priv = {
    .is_running = false,
    .frequency_hz = 0,  /* 在初始化时设置 */
};

#if !CONFIG_LISA_PM
/* AON Timer 事件回调 */
static void arcs_aon_timer_event_callback(uint32_t event, void *workspace)
{
    arcs_aon_timer_priv_data_t *data = (arcs_aon_timer_priv_data_t *)workspace;

    (void)event;

    if (!data) {
        return;
    }
    if (data->callback) {
        data->callback(data->user_data);
    }
}
#endif

#if CONFIG_LISA_PM
static uint32_t arcs_aon_timer_count_to_us(const arcs_aon_timer_priv_data_t *data, uint32_t count)
{
    uint64_t duration_us = (uint64_t)count * AON_TIMER_US_PER_SECOND;

    duration_us = (duration_us + data->frequency_hz - 1U) / data->frequency_hz;
    return (uint32_t)duration_us;
}

static uint32_t arcs_aon_timer_us_to_count(const arcs_aon_timer_priv_data_t *data, uint64_t duration_us)
{
    uint64_t count = duration_us * data->frequency_hz;

    count = (count + AON_TIMER_US_PER_SECOND - 1U) / AON_TIMER_US_PER_SECOND;
    return (count > 0xFFFFFFU) ? 0xFFFFFFU : (uint32_t)count;
}

static int arcs_aon_timer_arm_wakeup(uint64_t delay_us)
{
    uint64_t delay_ms = (delay_us + AON_TIMER_US_PER_MS - 1U) / AON_TIMER_US_PER_MS;

    /* HAL only accepts values strictly greater than PM_SLEEP_TIME_MIN. */
    if (delay_ms <= PM_SLEEP_TIME_MIN) {
        delay_ms = PM_SLEEP_TIME_MIN + 1U;
    }
    return pm_enable_timer_wakeup((uint32_t)delay_ms);
}

static void arcs_aon_timer_advance_periodic_deadline(arcs_aon_timer_priv_data_t *data, uint64_t now_us)
{
    uint64_t elapsed_periods;

    if (now_us < data->deadline_us) {
        /* PM intentionally wakes slightly before the requested deadline to
         * compensate restore latency. TIMER wake still consumes this period. */
        data->deadline_us += data->period_us;
        return;
    }
    elapsed_periods = ((now_us - data->deadline_us) / data->period_us) + 1U;
    data->deadline_us += elapsed_periods * data->period_us;
}
#endif

/* 获取硬件能力 */
static int arcs_aon_timer_get_capabilities(lisa_device_t *dev, lisa_hwtimer_capabilities_t *caps)
{
    if (!lisa_device_is_initialized(dev) || !caps) {
        return LISA_DEVICE_ERR_INVALID;
    }

    arcs_aon_timer_priv_data_t *data = (arcs_aon_timer_priv_data_t *)dev->priv_data;
    if (!data) {
        return LISA_DEVICE_ERR_INVALID;
    }

    caps->channel_count = 1;           /* AON Timer 只有1个通道 */
    caps->max_count = 0xFFFFFF;        /* 24位计数器 */
    caps->min_count = 1;
    caps->max_freq_hz = data->frequency_hz;  /* 使用实际的时钟频率 */
    caps->min_freq_hz = data->frequency_hz;
    caps->support_oneshot = true;      /* 支持单次模式 */
    caps->support_periodic = true;     /* 支持周期模式 */

    return LISA_DEVICE_OK;
}

/* 设置频率 */
static int arcs_aon_timer_set_frequency(lisa_device_t *dev, uint8_t channel, uint32_t freq_hz)
{
    if (!lisa_device_is_initialized(dev)) {
        return LISA_DEVICE_ERR_INVALID;
    }

    arcs_aon_timer_priv_data_t *data = (arcs_aon_timer_priv_data_t *)dev->priv_data;
    if (!data) {
        return LISA_DEVICE_ERR_INVALID;
    }

    /* 检查通道号 */
    if (channel != 0) {
        return LISA_DEVICE_ERR_RANGE;
    }

    /* AON Timer 只支持 Kconfig 配置的时钟源频率 */
    if (freq_hz != data->frequency_hz) {
        LISA_LOGE(LOG_TAG, "Invalid frequency: %d Hz, only %d Hz is supported", freq_hz, data->frequency_hz);
        return LISA_DEVICE_ERR_RANGE;
    }

    data->frequency_hz = freq_hz;

    return LISA_DEVICE_OK;
}

/* 启动定时器 */
static int arcs_aon_timer_start(lisa_device_t *dev, uint8_t channel, uint32_t count, lisa_hwtimer_mode_t mode)
{
    if (!lisa_device_is_initialized(dev)) {
        return LISA_DEVICE_ERR_INVALID;
    }

    arcs_aon_timer_priv_data_t *data = (arcs_aon_timer_priv_data_t *)dev->priv_data;
    if (!data) {
        return LISA_DEVICE_ERR_INVALID;
    }

    /* 检查通道号 */
    if (channel != 0) {
        return LISA_DEVICE_ERR_RANGE;
    }

    DEVICE_LOCK(data);

    /* 检查是否设置了回调函数，如果没有设置则不允许启动定时器
     * 避免 HAL 库中断处理时的空指针访问 */
    if (!data->callback) {
        LISA_LOGE(LOG_TAG, "Callback not set for channel %d, cannot start timer", channel);
        DEVICE_UNLOCK(data);
        return LISA_DEVICE_ERR_INVALID;
    }

    /* 检查count是否满足24bit有效范围 */
    if (count < 1 || count > 0xFFFFFF) {
        LISA_LOGE(LOG_TAG, "Count for channel %d is out of range, cannot start timer", channel);
        DEVICE_UNLOCK(data);
        return LISA_DEVICE_ERR_RANGE;
    }

#if CONFIG_LISA_PM
    if (!data->wakeup_configured || !data->wakeup_enabled) {
        LISA_LOGE(LOG_TAG, "AON timer is owned by lisa_pm; configure and enable wakeup before start");
        DEVICE_UNLOCK(data);
        return LISA_DEVICE_ERR_NOT_SUPPORT;
    }

    uint32_t period_us = arcs_aon_timer_count_to_us(data, count);
    if (period_us <= PM_SLEEP_TIME_MIN * 1000U) {
        LISA_LOGE(LOG_TAG, "Wakeup period must be greater than %d ms", PM_SLEEP_TIME_MIN);
        DEVICE_UNLOCK(data);
        return LISA_DEVICE_ERR_RANGE;
    }

    uint64_t now_us = vrtc_get_time_us();
    int ret = arcs_aon_timer_arm_wakeup(period_us);
    if (ret != 0) {
        DEVICE_UNLOCK(data);
        return ret;
    }

    data->count = count;
    data->period_us = period_us;
    data->deadline_us = now_us + period_us;
    data->mode = mode;
    data->is_running = true;

    DEVICE_UNLOCK(data);
    return LISA_DEVICE_OK;
#else

    /* 配置定时器模式和时钟源 */
    uint32_t control = HAL_AON_TIMER_INTERRUPT_Enabled;

    /* 根据模式选择定时器模式 */
    if (mode == LISA_HWTIMER_MODE_ONESHOT) {
        control |= HAL_AON_TIMER_MODE_Normal;
    } else {
        control |= HAL_AON_TIMER_MODE_Repeat;
    }

    /* 根据 Kconfig 配置选择时钟源 */
#ifdef CONFIG_LISA_HWTIMER_ARCS_AON_TIMER_CLK_XO32K
    control |= HAL_AON_TIMER_CLK_SEL_Xo32k;
#else
    control |= HAL_AON_TIMER_CLK_SEL_Rc32k;
#endif

    if (AON_TIMER_Control(data->aon_timer_handler, control) != CSK_DRIVER_OK) {
        DEVICE_UNLOCK(data);
        return LISA_DEVICE_ERR_IO;
    }

    /* 设置计数周期 */
    if (AON_TIMER_SetTimerPeriodByCount(data->aon_timer_handler, count) != CSK_DRIVER_OK) {
        DEVICE_UNLOCK(data);
        return LISA_DEVICE_ERR_IO;
    }

    /* 启动定时器 */
    if (AON_TIMER_StartTimer(data->aon_timer_handler) != CSK_DRIVER_OK) {
        DEVICE_UNLOCK(data);
        return LISA_DEVICE_ERR_IO;
    }

    data->is_running = true;

    DEVICE_UNLOCK(data);

    return LISA_DEVICE_OK;
#endif
}

/* 停止定时器 */
static int arcs_aon_timer_stop(lisa_device_t *dev, uint8_t channel)
{
    if (!lisa_device_is_initialized(dev)) {
        return LISA_DEVICE_ERR_INVALID;
    }

    arcs_aon_timer_priv_data_t *data = (arcs_aon_timer_priv_data_t *)dev->priv_data;
    if (!data) {
        return LISA_DEVICE_ERR_INVALID;
    }

    /* 检查通道号 */
    if (channel != 0) {
        return LISA_DEVICE_ERR_RANGE;
    }

    DEVICE_LOCK(data);

    if (!data->is_running) {
        DEVICE_UNLOCK(data);
        return LISA_DEVICE_ERR_INVALID;
    }

#if CONFIG_LISA_PM
    int ret = pm_disable_timer_wakeup();
    if (ret != 0) {
        DEVICE_UNLOCK(data);
        return ret;
    }
    data->deadline_us = 0;
#else
    AON_TIMER_StopTimer(data->aon_timer_handler);
#endif
    data->is_running = false;

    DEVICE_UNLOCK(data);

    return LISA_DEVICE_OK;
}

/* 重置定时器 */
static int arcs_aon_timer_reset(lisa_device_t *dev, uint8_t channel)
{
    if (!lisa_device_is_initialized(dev)) {
        return LISA_DEVICE_ERR_INVALID;
    }

    arcs_aon_timer_priv_data_t *data = (arcs_aon_timer_priv_data_t *)dev->priv_data;
    if (!data) {
        return LISA_DEVICE_ERR_INVALID;
    }

    /* 检查通道号 */
    if (channel != 0) {
        return LISA_DEVICE_ERR_RANGE;
    }

    DEVICE_LOCK(data);

    if (!data->is_running) {
        DEVICE_UNLOCK(data);
        return LISA_DEVICE_ERR_INVALID;
    }

#if CONFIG_LISA_PM
    uint64_t now_us = vrtc_get_time_us();
    int ret = arcs_aon_timer_arm_wakeup(data->period_us);
    if (ret != 0) {
        DEVICE_UNLOCK(data);
        return ret;
    }
    data->deadline_us = now_us + data->period_us;
#else
    /* AON Timer 没有独立的reset功能，通过停止再启动实现 */
    AON_TIMER_StopTimer(data->aon_timer_handler);
    AON_TIMER_StartTimer(data->aon_timer_handler);
#endif

    DEVICE_UNLOCK(data);

    return LISA_DEVICE_OK;
}

/* 获取当前计数值 */
static int arcs_aon_timer_get_value(lisa_device_t *dev, uint8_t channel, uint32_t *count)
{
    if (!lisa_device_is_initialized(dev) || !count) {
        return LISA_DEVICE_ERR_INVALID;
    }

    arcs_aon_timer_priv_data_t *data = (arcs_aon_timer_priv_data_t *)dev->priv_data;
    if (!data) {
        return LISA_DEVICE_ERR_INVALID;
    }

    /* 检查通道号 */
    if (channel != 0) {
        return LISA_DEVICE_ERR_RANGE;
    }

#if CONFIG_LISA_PM
    DEVICE_LOCK(data);
    if (!data->is_running) {
        *count = 0;
    } else {
        uint64_t now_us = vrtc_get_time_us();
        uint64_t remaining_us = (now_us < data->deadline_us) ? data->deadline_us - now_us : 0;
        *count = arcs_aon_timer_us_to_count(data, remaining_us);
    }
    DEVICE_UNLOCK(data);
#else
    AON_TIMER_ReadTimerCount(data->aon_timer_handler, count);
#endif

    return LISA_DEVICE_OK;
}

/* 设置回调函数 */
static int arcs_aon_timer_set_callback(lisa_device_t *dev, uint8_t channel,
                                        lisa_hwtimer_callback_t callback, void *user_data)
{
    if (!lisa_device_is_initialized(dev)) {
        return LISA_DEVICE_ERR_INVALID;
    }

    arcs_aon_timer_priv_data_t *data = (arcs_aon_timer_priv_data_t *)dev->priv_data;
    if (!data) {
        return LISA_DEVICE_ERR_INVALID;
    }

    /* 检查通道号 */
    if (channel != 0) {
        return LISA_DEVICE_ERR_RANGE;
    }

    DEVICE_LOCK(data);

    data->callback = callback;
    data->user_data = user_data;

    DEVICE_UNLOCK(data);

    return LISA_DEVICE_OK;
}

/* AON Timer API 实现 */
static const lisa_hwtimer_api_t arcs_aon_timer_api = {
    .get_capabilities = arcs_aon_timer_get_capabilities,
    .set_frequency = arcs_aon_timer_set_frequency,
    .start = arcs_aon_timer_start,
    .stop = arcs_aon_timer_stop,
    .reset = arcs_aon_timer_reset,
    .get_value = arcs_aon_timer_get_value,
    .set_callback = arcs_aon_timer_set_callback,
};

/**
 * @brief OS 资源初始化（mutex），仅 _init 阶段调用一次，跨 suspend/resume 保留
 */
static int arcs_aon_timer_init_resources(arcs_aon_timer_priv_data_t *priv)
{
    /* 根据配置选择时钟源 */
#ifdef CONFIG_LISA_HWTIMER_ARCS_AON_TIMER_CLK_XO32K
    /* 使用外部32K晶振，固定频率 */
    priv->frequency_hz = AON_TIMER_CLK_XO32K;
#else
    /* 使用内部RC32K，通过CRM动态获取频率 */
    priv->frequency_hz = CRM_GetSrcFreq(CRM_IpSrcAon32kClk);
#endif

    priv->mutex = lisa_mutex_create();
    if (!priv->mutex) {
        LISA_LOGE(LOG_TAG, "Failed to create mutex");
        return LISA_DEVICE_ERR_INIT_FAIL;
    }
    return LISA_DEVICE_OK;
}

/**
 * @brief 幂等的 AON Timer HAL 硬件初始化
 *
 * always-on 域硬件 retention，启动期 _init 与（如有）唤醒后 resume_restore 共用。
 * 这里仍按 Setup S.2 拆分，保持与其他驱动一致的形态。
 */
static int arcs_aon_timer_init_hw(arcs_aon_timer_priv_data_t *priv)
{
#if CONFIG_LISA_PM
    /* lisa_pm/vrtc owns the shared physical AON_TIMER and initializes it later. */
    (void)priv;
    return LISA_DEVICE_OK;
#else
    priv->aon_timer_handler = AON_TIMER();
    if (!priv->aon_timer_handler) {
        return LISA_DEVICE_ERR_INIT_FAIL;
    }

    AON_TIMER_Initialize(priv->aon_timer_handler, arcs_aon_timer_event_callback, priv);
    AON_TIMER_PowerControl(priv->aon_timer_handler, CSK_POWER_FULL);

    return LISA_DEVICE_OK;
#endif
}

/* AON Timer 初始化函数 */
static int arcs_aon_timer_init(void)
{
    int ret = arcs_aon_timer_init_resources(&arcs_aon_timer_priv);
    if (ret != LISA_DEVICE_OK) {
        return ret;
    }

    return arcs_aon_timer_init_hw(&arcs_aon_timer_priv);
}

/* ===== 设备反初始化函数 ===== */

/**
 * @brief 停止并释放 AON Timer 设备的全部软硬件资源，恢复芯片上电初始状态
 *
 * 由 lisa_device_destroy() 调用。释放顺序与 _init 申请相反：
 *   1) HAL 下电：先 AON_TIMER_PowerControl(OFF) 再 AON_TIMER_Uninitialize；
 *   2) 释放 OS 资源 mutex；
 *   3) memset 整个 priv，回到 _init 之前的零初值。
 *
 * 注意：AON Timer 位于 always-on 域，PM 自动轻睡眠路径下 check_idle 恒返 1、绝不销毁
 * 本设备（否则会破坏唤醒源 / 心跳语义）；本 deinit 仅服务于业务显式 lisa_device_destroy()。
 * 约定：调用方需保证此时无并发业务在使用本设备。
 */
static int arcs_aon_timer_deinit(void)
{
    arcs_aon_timer_priv_data_t *priv = &arcs_aon_timer_priv;

#if CONFIG_LISA_PM
    if (priv->wakeup_enabled) {
        (void)pm_disable_timer_wakeup();
    }
#else
    if (priv->aon_timer_handler) {
        AON_TIMER_PowerControl(priv->aon_timer_handler, CSK_POWER_OFF);
        AON_TIMER_Uninitialize(priv->aon_timer_handler);
    }
#endif

    if (priv->mutex) {
        lisa_mutex_delete(priv->mutex);
    }

    memset(&arcs_aon_timer_priv, 0, sizeof(arcs_aon_timer_priv));
    return LISA_DEVICE_OK;
}

#if CONFIG_LISA_PM
/* ===== System PM 回调 =====
 *
 * AON Timer 位于 always-on 域并由 VRTC 管理，因此无需 prepare_suspend，
 * check_idle 始终允许系统睡眠。resume_restore 根据唤醒原因和绝对截止时间
 * 完成单次定时器收尾或周期定时器重装，并分发业务回调。
 */
static int32_t arcs_aon_timer_pm_check_idle(void *ctx)
{
    (void)ctx;
    return 1;
}

static int32_t arcs_aon_timer_pm_resume_restore(void *ctx)
{
    arcs_aon_timer_priv_data_t *data = (arcs_aon_timer_priv_data_t *)ctx;
    uint64_t now_us;
    bool expired;

    if (!data || !data->wakeup_enabled || !data->is_running) {
        return 0;
    }

    now_us = vrtc_get_time_us();
    expired = lisa_pm_get_wakeup_cause() == LISA_PM_WAKEUP_TIMER || now_us >= data->deadline_us;
    if (!expired) {
        return arcs_aon_timer_arm_wakeup(data->deadline_us - now_us);
    }

    if (data->mode == LISA_HWTIMER_MODE_ONESHOT) {
        data->is_running = false;
        data->deadline_us = 0;
        (void)pm_disable_timer_wakeup();
    } else {
        arcs_aon_timer_advance_periodic_deadline(data, now_us);
        int ret = arcs_aon_timer_arm_wakeup(data->deadline_us - now_us);
        if (ret != 0) {
            data->is_running = false;
            return ret;
        }
    }

    if (data->callback) {
        data->callback(data->user_data);
    }
    return 0;
}

static const lisa_pm_system_ops_t arcs_aon_timer_pm_ops = {
    .check_idle      = arcs_aon_timer_pm_check_idle,
    .prepare_suspend = NULL,
    .resume_restore  = arcs_aon_timer_pm_resume_restore,
};

static int32_t arcs_aon_timer_wakeup_configure(lisa_device_t *dev, uint32_t sub_idx, uint32_t trigger)
{
    arcs_aon_timer_priv_data_t *data;

    (void)trigger;
    if (!lisa_device_is_initialized(dev)) {
        return LISA_DEVICE_ERR_INVALID;
    }
    if (sub_idx >= AON_TIMER_WAKEUP_CHANNEL_COUNT) {
        return LISA_DEVICE_ERR_RANGE;
    }
    data = (arcs_aon_timer_priv_data_t *)dev->priv_data;
    data->wakeup_configured = true;
    return 0;
}

static int32_t arcs_aon_timer_wakeup_clear(lisa_device_t *dev, uint32_t sub_idx)
{
    arcs_aon_timer_priv_data_t *data;

    if (!lisa_device_is_initialized(dev)) {
        return LISA_DEVICE_ERR_INVALID;
    }
    if (sub_idx >= AON_TIMER_WAKEUP_CHANNEL_COUNT) {
        return LISA_DEVICE_ERR_RANGE;
    }
    data = (arcs_aon_timer_priv_data_t *)dev->priv_data;
    data->wakeup_configured = false;
    return 0;
}

static int32_t arcs_aon_timer_wakeup_set_enabled(lisa_device_t *dev, bool enable)
{
    arcs_aon_timer_priv_data_t *data;

    if (!lisa_device_is_initialized(dev)) {
        return LISA_DEVICE_ERR_INVALID;
    }
    data = (arcs_aon_timer_priv_data_t *)dev->priv_data;

    DEVICE_LOCK(data);
    if (enable) {
        if (!data->wakeup_configured) {
            DEVICE_UNLOCK(data);
            return 0;
        }
        data->wakeup_enabled = true;
        DEVICE_UNLOCK(data);
        return 0;
    }

    if (data->is_running) {
        int ret = pm_disable_timer_wakeup();
        if (ret != 0) {
            DEVICE_UNLOCK(data);
            return ret;
        }
        data->is_running = false;
        data->deadline_us = 0;
    }
    data->wakeup_enabled = false;
    DEVICE_UNLOCK(data);
    return 0;
}

static const lisa_pm_wakeup_ops_t arcs_aon_timer_wakeup_ops = {
    .configure   = arcs_aon_timer_wakeup_configure,
    .clear       = arcs_aon_timer_wakeup_clear,
    .set_enabled = arcs_aon_timer_wakeup_set_enabled,
};
#endif /* CONFIG_LISA_PM */


LISA_DEVICE_REGISTER_DEINIT(aon_timer, &arcs_aon_timer_api, &arcs_aon_timer_priv, NULL, arcs_aon_timer_init,
                            arcs_aon_timer_deinit, LISA_DEVICE_LEVEL_NORMAL, LISA_DEVICE_PRIORITY_NORMAL);
#if CONFIG_LISA_PM
LISA_DEVICE_PM_ATTACH(aon_timer, &arcs_aon_timer_pm_ops, &arcs_aon_timer_wakeup_ops, &arcs_aon_timer_priv);
#endif
