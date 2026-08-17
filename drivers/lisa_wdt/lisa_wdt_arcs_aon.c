/*
 * Copyright (c) 2025, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file lisa_wdt_arcs_aon.c
 * @brief LISA WDT ARCS AON 看门狗适配层（设备名 wdt_aon）
 *
 * ARCS 上有两颗应用可用的看门狗：
 *   - `wdt0`（lisa_wdt_arcs.c）：AP_WDT / CP_WDT，由 BOOT_HARTID 决定。两阶段
 *     （中断阶段 → 复位阶段），复位只覆盖本核所在的域。
 *   - `wdt_aon`（本文件）：AON 域的独立看门狗。单阶段，复位域可选 CORE(DBB)
 *     或 PMU，超时可以完全不经过中断、由硬件直接发起复位。
 *
 * 为什么需要 wdt_aon：core WDT 的兜底能力依赖「中断能进来」或「本核复位域够
 * 大」。一旦异常处理器关中断后死循环（system.c 的 system_default_exception_handler
 * 就是这个形态），中断阶段的回调永远不会执行，只剩硬件复位阶段生效，而它只
 * 复位本核所在的域——另一个核继续跑，共享内存（IPC vring 等）保持旧状态，
 * 复位后的核会读到脏数据。AON 看门狗在 RESET 模式下由硬件直接复位，不依赖
 * 任何软件参与，复位域也可覆盖整个数字域。
 *
 * ## lisa_wdt_config_t 在 AON 上的语义
 *
 * AON 看门狗只有一个计数器（24 bit @32K），没有 core WDT 的两级结构，所以：
 *
 *   - 总窗口 = `int_timeout_ms + rst_timeout_ms`，装载到 LOADVAL。
 *   - `rst_timeout_ms > 0` → RESET 模式：超时直接硬件复位，**不产生中断**，
 *     `lisa_wdt_set_callback()` 注册的回调不会被调用。
 *   - `rst_timeout_ms == 0` → INT 模式：超时只触发中断并调用回调，不复位。
 *
 * 这样映射的好处是从 `wdt0` 迁移过来时「复位时刻」保持一致：wdt0 配
 * `{16384, 512}` 表示 16.384s 触发中断、再过 0.512s 复位，合计 16.896s 复位；
 * wdt_aon 用同一份配置得到 16.896s 复位，只是中间少了那次中断回调。
 */

#include "lisa_wdt.h"
#include "Driver_AON_WDT.h"
#include <stddef.h>
#include <string.h>
#include <lisa_mutex.h>

#if CONFIG_LISA_PM
#include "lisa_pm.h"
#endif

#define LOG_TAG "lisa_wdt_aon"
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

/* ===== AON WDT 硬件参数 ===== */
/* AON 看门狗固定挂在 32K 上，没有时钟源选择位。 */
#define AON_WDT_CLK_HZ          32000UL
/* REG_AONWDTTIMER_LOADVAL 只有 24 bit（aon_wdt_reg.h: LOADVAL[23:0]）。 */
#define AON_WDT_LOADVAL_MAX     0xFFFFFFUL
/* 24 bit / 32K ≈ 524287ms，取整后作为对外可配置的上限。 */
#define AON_WDT_TIMEOUT_MAX_MS  (AON_WDT_LOADVAL_MAX / (AON_WDT_CLK_HZ / 1000UL))

/* 复位域：Kconfig 二选一。CORE(DBB) 是 SDK 实板用例
 * test/framework/sys_reset_reason 验证过的取值；PMU 域更深，仅在实测发现
 * CORE 域覆盖不到目标核时才需要切换。 */
#if CONFIG_LISA_WDT_ARCS_AON_RST_PMU
#define AON_WDT_RST_DOMAIN      HAL_AON_WDT_RST_PMU_DOMAIN
#define AON_WDT_RST_DOMAIN_NAME "pmu"
#else
#define AON_WDT_RST_DOMAIN      HAL_AON_WDT_RST_CORE_DOMAIN
#define AON_WDT_RST_DOMAIN_NAME "core"
#endif

/* ===== WDT 设备私有数据 ===== */
typedef struct {
    void *hal_handler;                    /* HAL AON WDT 句柄 */
    lisa_mutex_t *mutex;                  /* 互斥锁 */
    lisa_wdt_config_t config;             /* 当前配置 */
    lisa_wdt_state_t state;               /* 当前状态 */
    lisa_wdt_callback_t callback;         /* 超时回调函数（仅 INT 模式有效）*/
    void *user_data;                      /* 用户数据 */
    bool reset_mode;                      /* true: 超时硬件复位；false: 超时只中断 */
    uint32_t loadval;                     /* 已换算的 LOADVAL 计数值 */
    uint32_t configured_timeout_ms;       /* 已配置的总超时时间（毫秒）*/
} lisa_wdt_aon_priv_t;

/* ===== WDT 设备静态实例 ===== */
static lisa_wdt_aon_priv_t wdt_aon_priv;

/* ===== 内部辅助函数 ===== */

/**
 * @brief HAL 中断回调函数（仅 INT 模式会走到）
 *
 * 注意：此函数在中断上下文中执行，应尽量简短快速。
 * HAL 的 AON_WDT_Handler 已经写过 REG_AON_WDT_IRQ_CLR 清中断源，这里不再动
 * 寄存器。RESET 模式下硬件直接复位，不会产生中断，本函数不会被调用。
 */
static void aon_wdt_hal_irq_callback(void *workspace)
{
    lisa_wdt_aon_priv_t *priv = (lisa_wdt_aon_priv_t *)workspace;
    if (!priv) {
        return;
    }

    /* 中断上下文中直接赋值是安全的 */
    priv->state = LISA_WDT_STATE_EXPIRED;

    if (priv->callback) {
        priv->callback(priv->user_data);
    }
}

/**
 * @brief 把毫秒换算成 AON WDT 的 LOADVAL 计数值
 *
 * @param timeout_ms 超时时间（毫秒）
 * @param loadval 输出参数，装载计数值
 *
 * @return LISA_DEVICE_OK 成功
 * @return LISA_DEVICE_ERR_RANGE 超出 24 bit 计数范围
 *
 * @note AON 看门狗是线性计数器，不像 core WDT 那样只能取 2^N 档位，所以毫秒
 *       值可以精确落地，只有 1/32000s 的量化误差。
 */
static int ms_to_loadval(uint32_t timeout_ms, uint32_t *loadval)
{
    uint64_t count = ((uint64_t)timeout_ms * AON_WDT_CLK_HZ) / 1000ULL;

    if (count == 0ULL || count > (uint64_t)AON_WDT_LOADVAL_MAX) {
        return LISA_DEVICE_ERR_RANGE;
    }

    *loadval = (uint32_t)count;
    return LISA_DEVICE_OK;
}

/**
 * @brief 把当前 priv 里的配置写进硬件
 *
 * 分两次 Control 调用：HAL 的 AON_WDT_Control() 用同一个 arg 同时服务
 * TIME_CFG 和 INTERRUPT 两个分支，合并成一次调用会互相污染。调用顺序与
 * arcs-sdk/test/framework/sys_reset_reason 里实板验证过的写法保持一致。
 *
 * @note 调用方需持有 priv->mutex。
 */
static int aon_wdt_apply_config(lisa_wdt_aon_priv_t *priv)
{
    uint32_t control = AON_WDT_RST_DOMAIN;
    uint32_t arg = 1U;

    if (AON_WDT_Control(priv->hal_handler, HAL_AON_WDT_TIME_CFG, priv->loadval) != 0) {
        LISA_LOGE(LOG_TAG, "Failed to set AON WDT load value: %lu", (unsigned long)priv->loadval);
        return LISA_DEVICE_ERR_IO;
    }

    if (priv->reset_mode) {
        control |= HAL_AON_WDT_CTRL_RESET_MODE;
    } else {
        /* INT 模式下额外放开中断。HAL 把 HAL_AON_WDT_INTERRUPT_EN 映射到
         * REG_AON_WDTTIMER_CTRL.WDT_INT_MASK，arg 非零写 1，取值沿用 HAL
         * 自带用例 drv_demo/aon_wdt 的写法。 */
        control |= HAL_AON_WDT_CTRL_INT_MODE | HAL_AON_WDT_INTERRUPT_EN;
    }

    if (AON_WDT_Control(priv->hal_handler, control, arg) != 0) {
        LISA_LOGE(LOG_TAG, "Failed to set AON WDT mode: control=0x%08lx", (unsigned long)control);
        return LISA_DEVICE_ERR_IO;
    }

    return LISA_DEVICE_OK;
}

/* ===== ARCS AON WDT 实现函数 ===== */

/**
 * @brief 配置看门狗设备
 */
static int arcs_aon_wdt_setup(lisa_device_t *dev, const lisa_wdt_config_t *config)
{
    if (!lisa_device_is_initialized(dev) || !config) {
        return LISA_DEVICE_ERR_INVALID;
    }

    /* 总窗口 = 中断段 + 复位段，两者不能同时为 0 */
    uint64_t total_ms = (uint64_t)config->int_timeout_ms + (uint64_t)config->rst_timeout_ms;
    if (total_ms == 0ULL || total_ms > (uint64_t)AON_WDT_TIMEOUT_MAX_MS) {
        LISA_LOGE(LOG_TAG, "Invalid timeout: int=%lu ms rst=%lu ms (total must be 1..%lu ms)",
                  (unsigned long)config->int_timeout_ms, (unsigned long)config->rst_timeout_ms,
                  (unsigned long)AON_WDT_TIMEOUT_MAX_MS);
        return LISA_DEVICE_ERR_RANGE;
    }

    lisa_wdt_aon_priv_t *priv = (lisa_wdt_aon_priv_t *)dev->priv_data;

    DEVICE_LOCK(priv);

    /* 如果看门狗正在运行，先停止 */
    if (priv->state == LISA_WDT_STATE_RUNNING) {
        if (AON_WDT_Disable(priv->hal_handler) != 0) {
            DEVICE_UNLOCK(priv);
            LISA_LOGE(LOG_TAG, "Failed to disable AON WDT before setup");
            return LISA_DEVICE_ERR_IO;
        }
        priv->state = LISA_WDT_STATE_IDLE;
    }

    uint32_t loadval;
    if (ms_to_loadval((uint32_t)total_ms, &loadval) != LISA_DEVICE_OK) {
        DEVICE_UNLOCK(priv);
        LISA_LOGE(LOG_TAG, "Timeout %lu ms out of AON WDT range", (unsigned long)total_ms);
        return LISA_DEVICE_ERR_RANGE;
    }

    priv->config = *config;
    priv->loadval = loadval;
    priv->reset_mode = (config->rst_timeout_ms != 0U);

    int ret = aon_wdt_apply_config(priv);
    if (ret != LISA_DEVICE_OK) {
        DEVICE_UNLOCK(priv);
        return ret;
    }

    priv->configured_timeout_ms = (uint32_t)total_ms;
    priv->state = LISA_WDT_STATE_IDLE;

    DEVICE_UNLOCK(priv);

    LISA_LOGI(LOG_TAG, "AON WDT configured: timeout=%lu ms (int=%lu + rst=%lu), loadval=%lu, mode=%s, rst_domain=%s",
              (unsigned long)total_ms, (unsigned long)config->int_timeout_ms,
              (unsigned long)config->rst_timeout_ms, (unsigned long)loadval,
              priv->reset_mode ? "reset" : "interrupt", AON_WDT_RST_DOMAIN_NAME);

    return LISA_DEVICE_OK;
}

/**
 * @brief 启动看门狗
 */
static int arcs_aon_wdt_start(lisa_device_t *dev)
{
    if (!lisa_device_is_initialized(dev)) {
        return LISA_DEVICE_ERR_INVALID;
    }

    lisa_wdt_aon_priv_t *priv = (lisa_wdt_aon_priv_t *)dev->priv_data;

    DEVICE_LOCK(priv);

    if (priv->configured_timeout_ms == 0U) {
        DEVICE_UNLOCK(priv);
        LISA_LOGE(LOG_TAG, "AON WDT not configured, call setup first");
        return LISA_DEVICE_ERR_NOT_READY;
    }

    if (priv->state == LISA_WDT_STATE_RUNNING) {
        DEVICE_UNLOCK(priv);
        return LISA_DEVICE_OK;
    }

    if (AON_WDT_Enable(priv->hal_handler) != 0) {
        DEVICE_UNLOCK(priv);
        LISA_LOGE(LOG_TAG, "Failed to enable AON WDT");
        return LISA_DEVICE_ERR_IO;
    }

    priv->state = LISA_WDT_STATE_RUNNING;

    DEVICE_UNLOCK(priv);

    LISA_LOGI(LOG_TAG, "AON WDT started: timeout=%lu ms, mode=%s",
              (unsigned long)priv->configured_timeout_ms, priv->reset_mode ? "reset" : "interrupt");
    return LISA_DEVICE_OK;
}

/**
 * @brief 停止看门狗
 */
static int arcs_aon_wdt_stop(lisa_device_t *dev)
{
    if (!lisa_device_is_initialized(dev)) {
        return LISA_DEVICE_ERR_INVALID;
    }

    lisa_wdt_aon_priv_t *priv = (lisa_wdt_aon_priv_t *)dev->priv_data;

    DEVICE_LOCK(priv);

    if (priv->state != LISA_WDT_STATE_RUNNING) {
        DEVICE_UNLOCK(priv);
        return LISA_DEVICE_OK;
    }

    if (AON_WDT_Disable(priv->hal_handler) != 0) {
        DEVICE_UNLOCK(priv);
        LISA_LOGE(LOG_TAG, "Failed to disable AON WDT");
        return LISA_DEVICE_ERR_IO;
    }

    priv->state = LISA_WDT_STATE_IDLE;

    DEVICE_UNLOCK(priv);

    LISA_LOGI(LOG_TAG, "AON WDT stopped");
    return LISA_DEVICE_OK;
}

/**
 * @brief 喂狗（重置看门狗计数器）
 */
static int arcs_aon_wdt_feed(lisa_device_t *dev)
{
    if (!lisa_device_is_initialized(dev)) {
        return LISA_DEVICE_ERR_INVALID;
    }

    lisa_wdt_aon_priv_t *priv = (lisa_wdt_aon_priv_t *)dev->priv_data;

    DEVICE_LOCK(priv);

    if (priv->state != LISA_WDT_STATE_RUNNING) {
        DEVICE_UNLOCK(priv);
        LISA_LOGW(LOG_TAG, "AON WDT not running, feed ignored");
        return LISA_DEVICE_ERR_NOT_READY;
    }

    if (AON_WDT_Refresh(priv->hal_handler) != 0) {
        DEVICE_UNLOCK(priv);
        LISA_LOGE(LOG_TAG, "Failed to refresh AON WDT");
        return LISA_DEVICE_ERR_IO;
    }

    DEVICE_UNLOCK(priv);

    LISA_LOGD(LOG_TAG, "AON WDT fed");
    return LISA_DEVICE_OK;
}

/**
 * @brief 获取剩余时间
 *
 * @note AON WDT 只有 LOADVAL 装载寄存器，没有当前计数值寄存器，无法读出真实
 *       剩余时间，这里与 wdt0 保持一致，返回配置的总超时时间。
 */
static int arcs_aon_wdt_get_remaining_time(lisa_device_t *dev, uint32_t *remaining_ms)
{
    if (!lisa_device_is_initialized(dev) || !remaining_ms) {
        return LISA_DEVICE_ERR_INVALID;
    }

    lisa_wdt_aon_priv_t *priv = (lisa_wdt_aon_priv_t *)dev->priv_data;

    DEVICE_LOCK(priv);

    if (priv->state != LISA_WDT_STATE_RUNNING) {
        DEVICE_UNLOCK(priv);
        *remaining_ms = 0;
        return LISA_DEVICE_ERR_NOT_READY;
    }

    *remaining_ms = priv->configured_timeout_ms;

    DEVICE_UNLOCK(priv);

    return LISA_DEVICE_OK;
}

/**
 * @brief 获取看门狗状态
 */
static int arcs_aon_wdt_get_state(lisa_device_t *dev, lisa_wdt_state_t *state)
{
    if (!lisa_device_is_initialized(dev) || !state) {
        return LISA_DEVICE_ERR_INVALID;
    }

    lisa_wdt_aon_priv_t *priv = (lisa_wdt_aon_priv_t *)dev->priv_data;

    DEVICE_LOCK(priv);
    *state = priv->state;
    DEVICE_UNLOCK(priv);

    return LISA_DEVICE_OK;
}

/**
 * @brief 设置超时回调函数
 *
 * @note 只在 INT 模式（setup 时 rst_timeout_ms == 0）下有效。RESET 模式由硬件
 *       直接复位，不产生中断，回调永远不会被调用——这正是 wdt_aon 相对 wdt0
 *       的意义所在，不要依赖回调做复位动作。
 * @note 这里只更新 priv，不重新调用 AON_WDT_Initialize()：HAL 侧的
 *       aon_wdt_hal_irq_callback 在 _init 阶段一次性注册，运行期无需变更。
 */
static int arcs_aon_wdt_set_callback(lisa_device_t *dev, lisa_wdt_callback_t callback, void *user_data)
{
    if (!lisa_device_is_initialized(dev)) {
        return LISA_DEVICE_ERR_INVALID;
    }

    lisa_wdt_aon_priv_t *priv = (lisa_wdt_aon_priv_t *)dev->priv_data;

    DEVICE_LOCK(priv);

    priv->callback = callback;
    priv->user_data = user_data;

    bool reset_mode = priv->reset_mode;

    DEVICE_UNLOCK(priv);

    if (callback && reset_mode) {
        LISA_LOGW(LOG_TAG, "AON WDT is in reset mode, timeout callback will never run");
    }

    LISA_LOGD(LOG_TAG, "AON WDT callback %s", callback ? "set" : "cleared");
    return LISA_DEVICE_OK;
}

/* ===== ARCS AON WDT API 实例 ===== */
static const lisa_wdt_api_t arcs_aon_wdt_api = {
    .setup = arcs_aon_wdt_setup,
    .start = arcs_aon_wdt_start,
    .stop = arcs_aon_wdt_stop,
    .feed = arcs_aon_wdt_feed,
    .get_remaining_time = arcs_aon_wdt_get_remaining_time,
    .get_state = arcs_aon_wdt_get_state,
    .set_callback = arcs_aon_wdt_set_callback,
};

/* ===== 设备初始化函数 ===== */

/**
 * @brief 创建 OS 资源（仅一次，启动期调用）
 */
static int arcs_aon_wdt_init_resources(lisa_wdt_aon_priv_t *priv)
{
    priv->mutex = lisa_mutex_create();
    if (!priv->mutex) {
        LISA_LOGE(LOG_TAG, "Failed to create mutex");
        return LISA_DEVICE_ERR_INIT_FAIL;
    }
    return LISA_DEVICE_OK;
}

/**
 * @brief 幂等的 HAL 硬件初始化
 *
 * 顺序必须是 Initialize → PowerControl(FULL)：HAL 的 AON_WDT_PowerControl()
 * 要求 flags 里有 INITIALIZED 位，而它自己会把 flags 直接覆写成 POWERED
 * （见 driver/aon_wdt/aon_wdt.c）。中断回调保存在 info 里，不受 flags 覆写
 * 影响，所以运行期不需要、也不应该再次调用 AON_WDT_Initialize()。
 */
static int arcs_aon_wdt_init_hw(lisa_wdt_aon_priv_t *priv)
{
    priv->hal_handler = AON_WDT();
    if (!priv->hal_handler) {
        LISA_LOGE(LOG_TAG, "Failed to get AON WDT handler");
        return LISA_DEVICE_ERR_INIT_FAIL;
    }

    if (AON_WDT_Initialize(priv->hal_handler, aon_wdt_hal_irq_callback, priv) != 0) {
        LISA_LOGE(LOG_TAG, "Failed to initialize AON WDT");
        return LISA_DEVICE_ERR_INIT_FAIL;
    }

    if (AON_WDT_PowerControl(priv->hal_handler, CSK_POWER_FULL) != 0) {
        LISA_LOGE(LOG_TAG, "Failed to power on AON WDT");
        return LISA_DEVICE_ERR_INIT_FAIL;
    }

    /* HW 刚上电；把 app 可见状态重置为 IDLE，强制业务重新 setup() + start()，
     * 避免上层根据陈旧 state 继续 feed 一颗还没配置的狗。 */
    priv->state = LISA_WDT_STATE_IDLE;
    memset(&priv->config, 0, sizeof(priv->config));
    priv->reset_mode = false;
    priv->loadval = 0;
    priv->configured_timeout_ms = 0;

    return LISA_DEVICE_OK;
}

static int arcs_aon_wdt_init(void)
{
    memset(&wdt_aon_priv, 0, sizeof(lisa_wdt_aon_priv_t));

    int ret = arcs_aon_wdt_init_resources(&wdt_aon_priv);
    if (ret != LISA_DEVICE_OK) {
        return ret;
    }

    ret = arcs_aon_wdt_init_hw(&wdt_aon_priv);
    if (ret != LISA_DEVICE_OK) {
        return ret;
    }

    LISA_LOGI(LOG_TAG, "AON WDT initialized successfully (max timeout %lu ms, rst_domain=%s)",
              (unsigned long)AON_WDT_TIMEOUT_MAX_MS, AON_WDT_RST_DOMAIN_NAME);

    return LISA_DEVICE_OK;
}

/* ===== 设备反初始化函数 ===== */

/**
 * @brief 停止并释放 AON WDT 的全部软硬件资源
 *
 * AON_WDT_Disable() 是这里唯一不能失败的动作——只要计数器停了，就不会在睡眠
 * 或重配置期间误复位。后面两步是尽力而为：AON_WDT_PowerControl(CSK_POWER_OFF)
 * 会检查 flags 里的 INITIALIZED 位，而 PowerControl(FULL) 已经把 flags 覆写成
 * 了 POWERED，所以这一步大概率返回错误、IRQ 保持注册状态；本驱动的 ISR 在
 * 计数器停止后不会再被触发，因此可以接受，只记日志不当失败处理。
 */
static int arcs_aon_wdt_deinit(void)
{
    lisa_wdt_aon_priv_t *priv = &wdt_aon_priv;

    if (priv->hal_handler) {
        if (AON_WDT_Disable(priv->hal_handler) != 0) {
            LISA_LOGE(LOG_TAG, "Failed to disable AON WDT during deinit");
        }
        if (AON_WDT_PowerControl(priv->hal_handler, CSK_POWER_OFF) != 0) {
            LISA_LOGD(LOG_TAG, "AON WDT power off skipped (HAL flags already consumed)");
        }
        (void)AON_WDT_Uninitialize(priv->hal_handler);
    }

    if (priv->mutex) {
        lisa_mutex_delete(priv->mutex);
    }

    memset(&wdt_aon_priv, 0, sizeof(lisa_wdt_aon_priv_t));
    return LISA_DEVICE_OK;
}

#if CONFIG_LISA_PM
/* ===== System PM 回调 =====
 *
 * AON 看门狗位于 always-on 域，睡眠期间计数器**不会**停，比 core WDT 更需要
 * 这个 check_idle：只要它在 RUNNING，就阻塞 AUTO_LIGHT_SLEEP，避免睡过头被误
 * 复位。需要真正进睡眠的路径应在睡前 lisa_device_destroy(wdt_aon)、唤醒后
 * lisa_device_reinit(wdt_aon) 并重新 setup() + start()。
 * 只读 priv->state，不取 mutex / 不读 HAL。
 */
static int32_t arcs_aon_wdt_pm_check_idle(void *ctx)
{
    lisa_wdt_aon_priv_t *priv = (lisa_wdt_aon_priv_t *)ctx;
    if (priv == NULL) {
        return 1; /* 上下文异常时允许睡眠，不阻塞整机 */
    }
    return (priv->state == LISA_WDT_STATE_RUNNING) ? 0 : 1;
}

static const lisa_pm_system_ops_t arcs_aon_wdt_pm_ops = {
    .check_idle      = arcs_aon_wdt_pm_check_idle,
    .prepare_suspend = NULL,
    .resume_restore  = NULL,
};
#endif /* CONFIG_LISA_PM */

/* ===== 设备注册 ===== */

LISA_DEVICE_REGISTER_DEINIT(wdt_aon, &arcs_aon_wdt_api, &wdt_aon_priv, NULL, arcs_aon_wdt_init,
                            arcs_aon_wdt_deinit, LISA_DEVICE_LEVEL_NORMAL, LISA_DEVICE_PRIORITY_NORMAL);
#if CONFIG_LISA_PM
LISA_DEVICE_PM_ATTACH(wdt_aon, &arcs_aon_wdt_pm_ops, NULL, &wdt_aon_priv);
#endif
