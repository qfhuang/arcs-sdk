/*
 * Copyright (c) 2025, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "lisa_audio_venusa"
#include "lisa_log.h"

#include <string.h>
#include "lisa_audio.h"
#include "port/venusa/lisa_audio_internal.h"

#define lisa_audio_port_record_init       venusa_audio_record_init
#define lisa_audio_port_record_config     venusa_audio_record_config
#define lisa_audio_port_record_control    venusa_audio_record_control
#define lisa_audio_port_play_init         venusa_audio_play_init
#define lisa_audio_port_play_config       venusa_audio_play_config
#define lisa_audio_port_play_write        venusa_audio_play_write
#define lisa_audio_port_play_get_buffer   venusa_audio_play_get_buffer
#define lisa_audio_port_play_control      venusa_audio_play_control

#if CONFIG_LISA_PM
#include "lisa_pm.h"
#endif

#define MAX_AUDIO_OBSERVERS 4
#define WAIT_DATA_TIMEOUT    (20)
#define DISPATCH_QUEUE_SIZE (CONFIG_LISA_AUDIO_RECORD_BUFFER_COUNT - 1)
#define AUDIO_DIAG_PERIOD_MS (1000U)
#define AUDIO_TIMESTAMP_GAP_WARN_US (5000ULL)
#define AUDIO_TIMESTAMP_ORDER_RESYNC_US (16000ULL)


// Observer for the unified callback
typedef struct {
    lisa_audio_callback_t callback;
    void *user_data;
} audio_observer_t;

typedef struct {
    /* Driver sub-modules */
    lisa_audio_record_priv_t record;
    lisa_audio_play_priv_t play;

    /* Unified Dispatcher State */
    lisa_mutex_t *mutex;
    TaskHandle_t dispatch_task;

    /* Queues for pairing record and echo events */
    QueueHandle_t record_queue;
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
    QueueHandle_t echo_queue;
#endif

    /* Phase compensation (samples to skip) */
    lisa_audio_phase_compensation_t phase_comp;

    /* Unified Callback Observers */
    audio_observer_t observers[MAX_AUDIO_OBSERVERS];
    uint8_t observer_count;

    /* Track which streams are active */
    bool record_running;
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
    bool play_running;
    uint32_t echo_drop_samples;
#endif
    uint32_t record_drop_samples;

    volatile uint32_t pending_record_drops;  // Number of record frames to drop for sync
    volatile uint32_t pending_echo_drops;    // Number of echo frames to drop for
    volatile uint32_t record_queue_full_count;
    volatile uint32_t echo_queue_full_count;
    volatile uint32_t paired_frame_count;
    volatile uint32_t timestamp_gap_count;
    volatile uint64_t max_timestamp_gap_us;
    volatile uint32_t timestamp_order_drop_count;
    volatile uint32_t timestamp_order_resync_count;
    volatile uint64_t max_timestamp_order_gap_us;
    volatile uint32_t unpaired_wait_count;
} lisa_audio_priv_t;

static int audio_record_config(lisa_device_t *dev, const lisa_audio_record_config_t *config)
{
    lisa_audio_priv_t *priv = (lisa_audio_priv_t *)dev->priv_data;

    return lisa_audio_port_record_config(&priv->record, config);
}

static int audio_record_control(lisa_device_t *dev, uint32_t cmd, void *arg)
{
    lisa_audio_priv_t *priv = (lisa_audio_priv_t *)dev->priv_data;

    if (cmd == LISA_AUDIO_IOCTL_RECORD_START) {
        lisa_mutex_lock(priv->mutex, -1);
        xQueueReset(priv->record_queue);
        priv->record_drop_samples = 0;
        priv->pending_record_drops = 0;
        lisa_mutex_unlock(priv->mutex);
    }

    int ret = lisa_audio_port_record_control(&priv->record, cmd, arg);

    /* Track record running state */
    if (ret == LISA_DEVICE_OK) {
        lisa_mutex_lock(priv->mutex, -1);
        if (cmd == LISA_AUDIO_IOCTL_RECORD_START) {
            priv->record_running = true;
        } else if (cmd == LISA_AUDIO_IOCTL_RECORD_STOP) {
            priv->record_running = false;
            xQueueReset(priv->record_queue);
        }
        lisa_mutex_unlock(priv->mutex);
    }

    return ret;
}

static int audio_play_config(lisa_device_t *dev, const lisa_audio_play_config_t *config)
{
    lisa_audio_priv_t *priv = (lisa_audio_priv_t *)dev->priv_data;
    return lisa_audio_port_play_config(&priv->play, config);
}

static int audio_play_write(lisa_device_t *dev, const void *buffer, uint32_t samples)
{
    lisa_audio_priv_t *priv = (lisa_audio_priv_t *)dev->priv_data;
    return lisa_audio_port_play_write(&priv->play, buffer, samples);
}

static int audio_play_get_buffer(lisa_device_t *dev, void **buffer, uint32_t timeout_ms)
{
    lisa_audio_priv_t *priv = (lisa_audio_priv_t *)dev->priv_data;
    return lisa_audio_port_play_get_buffer(&priv->play, buffer, timeout_ms);
}

static int audio_play_control(lisa_device_t *dev, uint32_t cmd, void *arg)
{
    lisa_audio_priv_t *priv = (lisa_audio_priv_t *)dev->priv_data;

#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
    if (cmd == LISA_AUDIO_IOCTL_PLAY_STOP) {
        lisa_mutex_lock(priv->mutex, -1);
        priv->play_running = false;
        priv->echo_drop_samples = 0;
        priv->pending_echo_drops = 0;
        xQueueReset(priv->echo_queue);
        lisa_mutex_unlock(priv->mutex);
    }
#endif

    int ret = lisa_audio_port_play_control(&priv->play, cmd, arg);
    
    /* Track play running state */
    if (ret == LISA_DEVICE_OK) {
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
        lisa_mutex_lock(priv->mutex, -1);
        if (cmd == LISA_AUDIO_IOCTL_PLAY_START) {
            xQueueReset(priv->echo_queue);
            priv->play_running = true;
            priv->echo_drop_samples = 0;
            priv->pending_echo_drops = 0;
        } else if (cmd == LISA_AUDIO_IOCTL_PLAY_STOP) {
            priv->play_running = false;
        }
        lisa_mutex_unlock(priv->mutex);
#endif
    }
    
    return ret;
}

static int audio_ioctl(lisa_device_t *dev, uint8_t cmd, void *arg)
{
    lisa_audio_priv_t *priv = (lisa_audio_priv_t *)dev->priv_data;

    switch (cmd) {
        case LISA_AUDIO_IOCTL_SET_PHASE_COMPENSATION:
            if (!arg) {
                return LISA_DEVICE_ERR_INVALID;
            }
            lisa_mutex_lock(priv->mutex, -1);
            priv->phase_comp = *(lisa_audio_phase_compensation_t *)arg;
            lisa_mutex_unlock(priv->mutex);
            return LISA_DEVICE_OK;

        case LISA_AUDIO_IOCTL_GET_PHASE_COMPENSATION:
            if (!arg) {
                return LISA_DEVICE_ERR_INVALID;
            }
            lisa_mutex_lock(priv->mutex, -1);
            *(lisa_audio_phase_compensation_t *)arg = priv->phase_comp;
            lisa_mutex_unlock(priv->mutex);
            return LISA_DEVICE_OK;

        case LISA_AUDIO_IOCTL_PLAY_GET_STATUS:
            return lisa_audio_port_play_control(&priv->play, cmd, arg);

        default:
            return LISA_DEVICE_ERR_NOT_SUPPORT;
    }
}

static void audio_dispatch_thread(void *arg);

static int audio_register_callback(lisa_device_t *dev, lisa_audio_callback_t callback, void *user_data)
{
    lisa_audio_priv_t *priv = (lisa_audio_priv_t *)dev->priv_data;
    lisa_mutex_lock(priv->mutex, -1);

    if (priv->observer_count >= MAX_AUDIO_OBSERVERS) {
        lisa_mutex_unlock(priv->mutex);
        return LISA_DEVICE_ERR_NO_MEM;
    }

    for (int i = 0; i < priv->observer_count; i++) {
        if (priv->observers[i].callback == callback) {
            lisa_mutex_unlock(priv->mutex);
            return LISA_DEVICE_OK;
        }
    }

    priv->observers[priv->observer_count].callback = callback;
    priv->observers[priv->observer_count].user_data = user_data;
    priv->observer_count++;

    lisa_mutex_unlock(priv->mutex);
    return LISA_DEVICE_OK;
}

static int audio_unregister_callback(lisa_device_t *dev, lisa_audio_callback_t callback)
{
    lisa_audio_priv_t *priv = (lisa_audio_priv_t *)dev->priv_data;
    lisa_mutex_lock(priv->mutex, -1);

    int pos = -1;
    for (int i = 0; i < priv->observer_count; i++) {
        if (priv->observers[i].callback == callback) {
            pos = i;
            break;
        }
    }

    if (pos != -1) {
        for (int i = pos; i < priv->observer_count - 1; i++) {
            priv->observers[i] = priv->observers[i + 1];
        }
        priv->observer_count--;
    }

    lisa_mutex_unlock(priv->mutex);
    return LISA_DEVICE_OK;
}


static const lisa_audio_api_t audio_api = {
    .register_callback = audio_register_callback,
    .unregister_callback = audio_unregister_callback,
    .record_config = audio_record_config,
    .record_control = audio_record_control,
    .play_config = audio_play_config,
    .play_write = audio_play_write,
    .play_get_buffer = audio_play_get_buffer,
    .play_control = audio_play_control,
    .ioctl = audio_ioctl,
};

static lisa_audio_priv_t audio_priv = { 0 };

static void audio_diag_report(lisa_audio_priv_t *priv)
{
#if defined(CONFIG_LISA_AUDIO_DIAGNOSTICS)
    static uint32_t last_diag_ms;
    uint32_t now_ms = SysTimeMsGet();
    uint32_t echo_xfer_query_fail = 0;
    uint32_t echo_short = 0;
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
    echo_xfer_query_fail = priv->play.echo_xfer_query_fail_count;
    echo_short = priv->play.echo_short_block_count;
#endif
    if ((uint32_t)(now_ms - last_diag_ms) < AUDIO_DIAG_PERIOD_MS) {
        return;
    }
    LOGI("audio diag: rec_full=%u echo_full=%u paired=%u gap>%lluus=%u max_gap=%lluus order_drop=%u order_resync>%lluus=%u max_order_gap=%lluus wait=%u qrec=%u qecho=%u rec_xfer_query_fail=%u rec_short=%u echo_xfer_query_fail=%u echo_short=%u",
         priv->record_queue_full_count, priv->echo_queue_full_count,
         priv->paired_frame_count, AUDIO_TIMESTAMP_GAP_WARN_US,
         priv->timestamp_gap_count, priv->max_timestamp_gap_us,
         priv->timestamp_order_drop_count,
         AUDIO_TIMESTAMP_ORDER_RESYNC_US,
         priv->timestamp_order_resync_count,
         priv->max_timestamp_order_gap_us,
         priv->unpaired_wait_count,
         (unsigned int)uxQueueMessagesWaiting(priv->record_queue),
         (unsigned int)uxQueueMessagesWaiting(priv->echo_queue),
         priv->record.dma_xfer_query_fail_count,
         priv->record.dma_short_block_count,
         echo_xfer_query_fail,
         echo_short);
    last_diag_ms = now_ms;
#else
    (void)priv;
#endif
}

int audio_submit_event_from_isr(internal_audio_event_t *event)
{
    int ret = 0;
    if (!event) return LISA_DEVICE_ERR_INVALID;

    const bool in_isr = (xPortIsInsideInterrupt() == pdTRUE);
    BaseType_t yield = pdFALSE;
    /* Select target queue and skip counter based on event type */
    if (event->type == AUDIO_EVENT_TYPE_RECORD) {
        
        if(audio_priv.pending_record_drops > 0){
            audio_priv.pending_record_drops--;
            return 0;
        }

        if(audio_priv.phase_comp.record_skip_samples > audio_priv.record_drop_samples){
            audio_priv.record_drop_samples += event->samples;
            return 0;
        }
            /* Send to target queue */
        BaseType_t ok = in_isr
                      ? xQueueSendFromISR(audio_priv.record_queue, event, &yield)
                      : xQueueSend(audio_priv.record_queue, event, 0);
        if (ok != pdPASS) {
            /* ISR only counts; dispatcher emits a rate-limited summary. */
            audio_priv.record_queue_full_count++;
            audio_priv.pending_echo_drops++;
            ret = LISA_DEVICE_ERR_NO_MEM;
        }
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
    } else if (event->type == AUDIO_EVENT_TYPE_ECHO) {

        if (!audio_priv.play_running) {
            return 0;
        }

        if(audio_priv.pending_echo_drops > 0){
            audio_priv.pending_echo_drops--;
            return 0;
        }

        if(audio_priv.phase_comp.echo_skip_samples > audio_priv.echo_drop_samples){
            audio_priv.echo_drop_samples += event->samples;
            return 0;
        }

        /* Send to target queue */
        BaseType_t ok = in_isr
                      ? xQueueSendFromISR(audio_priv.echo_queue, event, &yield)
                      : xQueueSend(audio_priv.echo_queue, event, 0);
        if (ok != pdPASS) {
            /* ISR only counts; dispatcher emits a rate-limited summary. */
            audio_priv.echo_queue_full_count++;
            audio_priv.pending_record_drops++;
            ret = LISA_DEVICE_ERR_NO_MEM;
        }
#endif
    }

    if (in_isr) {
        portYIELD_FROM_ISR(yield);
    }

    return ret;
}


/**
 * @brief 创建 audio 设备的 OS 资源与子模块 HAL 句柄（仅启动期调用一次）
 *
 * 这里集中分配跨 suspend/resume 必须保留的全部资源：
 *   - 顶层 mutex / record_queue / echo_queue / dispatch_task
 *   - 子模块 record / play 的 HAL 句柄与 sub-priv 初始化（其内部 memset
 *     仅作用于 sub-priv，不会触碰顶层资源；submodule 的 OS 资源由后续
 *     audio_record_config / audio_play_config 按需创建，跨 PM 保留）
 *
 * resume_restore 路径不会调用本函数，避免对已存在 OS 句柄的二次创建/泄漏。
 */
static int lisa_audio_init_resources(lisa_audio_priv_t *priv)
{
    priv->mutex = lisa_mutex_create();
    if (!priv->mutex) {
        return LISA_DEVICE_ERR_INIT_FAIL;
    }

    /* Create queues for record and echo events */
    priv->record_queue = xQueueCreate(DISPATCH_QUEUE_SIZE, sizeof(internal_audio_event_t));
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
    priv->echo_queue = xQueueCreate(DISPATCH_QUEUE_SIZE, sizeof(internal_audio_event_t));
#endif

    if (!priv->record_queue
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
        || !priv->echo_queue
#endif
    ) {
        if (priv->record_queue) vQueueDelete(priv->record_queue);
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
        if (priv->echo_queue) vQueueDelete(priv->echo_queue);
#endif
        lisa_mutex_delete(priv->mutex);
        return LISA_DEVICE_ERR_NO_MEM;
    }

    if (xTaskCreate(audio_dispatch_thread, "audio_dispatch",
                    CONFIG_LISA_AUDIO_DISPATCH_TASK_STACK_SIZE / sizeof(StackType_t),
                    priv,
                    configMAX_PRIORITIES - CONFIG_LISA_AUDIO_DISPATCH_TASK_PRIORITY - 1,
                    &priv->dispatch_task) != pdPASS) {
        vQueueDelete(priv->record_queue);
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
        if (priv->echo_queue) vQueueDelete(priv->echo_queue);
#endif
        lisa_mutex_delete(priv->mutex);
        return LISA_DEVICE_ERR_INIT_FAIL;
    }

    int ret = lisa_audio_port_record_init(&priv->record);
    if (ret != LISA_DEVICE_OK) {
        return ret;
    }

    ret = lisa_audio_port_play_init(&priv->play);
    if (ret != LISA_DEVICE_OK) {
        return ret;
    }

    return LISA_DEVICE_OK;
}

/**
 * @brief 幂等的 HAL/codec 层重置；启动期与 resume_restore 共用
 *
 * audio 的子模块 (record / play) 没有提供原子的 HAL re-init 接口，且 sub-priv
 * 内含 _config 阶段分配的 OS 资源（queue / buffer pool / event group），重新
 * memset 会泄漏。因此本函数只负责把"运行标记"与本驱动层的同步业务字段拉回
 * 出口形态：codec / DMA / I2C 等掉电硬件由应用层 after_wake 重新配置
 * （详见 spec 注）。
 *
 * Red-line：不分配任何 OS 资源，不删除任何已有 OS 句柄，不释放堆内存。
 */
static int lisa_audio_init_hw(lisa_audio_priv_t *priv)
{
    if (priv == NULL) {
        return LISA_DEVICE_ERR_INVALID;
    }

    priv->record_running = false;
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
    priv->play_running = false;
    priv->echo_drop_samples = 0;
#endif
    priv->record_drop_samples = 0;
    priv->pending_record_drops = 0;
    priv->pending_echo_drops = 0;
    priv->record_queue_full_count = 0;
    priv->echo_queue_full_count = 0;
    priv->paired_frame_count = 0;
    priv->timestamp_gap_count = 0;
    priv->max_timestamp_gap_us = 0;
    priv->timestamp_order_drop_count = 0;
    priv->timestamp_order_resync_count = 0;
    priv->max_timestamp_order_gap_us = 0;
    priv->unpaired_wait_count = 0;

    return LISA_DEVICE_OK;
}

static int audio_init(void)
{
    memset(&audio_priv, 0, sizeof(audio_priv));

    int ret = lisa_audio_init_resources(&audio_priv);
    if (ret != LISA_DEVICE_OK) {
        return ret;
    }

    return lisa_audio_init_hw(&audio_priv);
}

#if CONFIG_LISA_PM
/* ===== System PM 三回调 =====
 *
 * 契约（详见 docs/superpowers/specs/2026-05-12-lisa-device-pm-ops-design.md §6.2）：
 * - check_idle：record_running / play_running 任一为真即阻塞睡眠，避免睡眠
 *   过程中 DMA / DAC / ADC 继续搬运数据。只读 priv 标记，不取 mutex / 不读 HAL。
 * - prepare_suspend：本驱动无直接 HAL 句柄，子模块的 codec / DMA 由应用层
 *   after_wake 负责重配置（spec 备注：codec 掉电后需 I2C 重配置）。本函数仅
 *   做防御性的运行标记清零；dispatch_task / record_queue / echo_queue /
 *   mutex / observers[] / 子模块 sub-priv 中的 OS 资源全部跨睡眠保留。
 * - resume_restore：复用 lisa_audio_init_hw，把驱动层的运行/同步字段拉回
 *   出口形态。HAL 层不在此处恢复，由应用层 after_wake 完成。
 *
 * Red-line check（spec §5）：
 *   1) _init_hw 不调 lisa_mutex_create / queue_create / xTaskCreate          ✓
 *   2) prepare_suspend 不释放 mutex / 不 vQueueDelete / 不 vTaskDelete       ✓
 *   3) prepare_suspend 不调 lisa_mem_free（无堆 buffer）                       ✓
 *   4) prepare_suspend 仅清运行/同步业务字段，不 memset 整 priv，OS 句柄保留 ✓
 *   5) resume_restore 不重建 OS 资源                                          ✓
 *   6) check_idle 只读 priv->record_running / play_running，无 lock / HAL    ✓
 *   7) _init_hw 幂等：纯字段赋值，重复调用无副作用                            ✓
 */
static int32_t lisa_audio_pm_check_idle(void *ctx)
{
    lisa_audio_priv_t *priv = (lisa_audio_priv_t *)ctx;
    if (priv == NULL) {
        return 1; /* 上下文异常时允许睡眠，不阻塞整机 */
    }
    if (priv->record_running) {
        return 0;
    }
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
    if (priv->play_running) {
        return 0;
    }
#endif
    return 1;
}

static int32_t lisa_audio_pm_prepare_suspend(void *ctx)
{
    lisa_audio_priv_t *priv = (lisa_audio_priv_t *)ctx;
    if (priv == NULL) {
        return -1;
    }

    /* check_idle 已拦截 running，这里再清一次防 stop→suspend 之间的窄竞态。
     * 不删除 dispatch_task / record_queue / echo_queue / mutex 等 OS 资源，
     * 也不 memset observers[] 数组、phase_comp 等业务配置（用户配置跨睡眠
     * 保留，可避免应用 after_wake 重新 register_callback / 重设相位）。 */
    priv->record_running = false;
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
    priv->play_running = false;
#endif
    return 0;
}

static int32_t lisa_audio_pm_resume_restore(void *ctx)
{
    lisa_audio_priv_t *priv = (lisa_audio_priv_t *)ctx;
    if (priv == NULL) {
        return -1;
    }
    return lisa_audio_init_hw(priv);
}

static const lisa_pm_system_ops_t lisa_audio_pm_ops = {
    .check_idle      = lisa_audio_pm_check_idle,
    .prepare_suspend = lisa_audio_pm_prepare_suspend,
    .resume_restore  = lisa_audio_pm_resume_restore,
};
#endif /* CONFIG_LISA_PM */

#if CONFIG_LISA_PM
#define LISA_AUDIO0_PM_OPS_PTR (&lisa_audio_pm_ops)
#else
#define LISA_AUDIO0_PM_OPS_PTR NULL
#endif

static void audio_dispatch_thread(void *arg)
{
    lisa_audio_priv_t *priv = (lisa_audio_priv_t *)arg;

    while (1) {
        internal_audio_event_t rec_evt = {0}, echo_evt = {0};

        if (priv->record_running
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
            || priv->play_running
#endif
        ) {

#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
            if (priv->play_running) {
                if (!priv->record_running ||
                    uxQueueMessagesWaiting(priv->echo_queue) == 0 ||
                    uxQueueMessagesWaiting(priv->record_queue) == 0) {
                    priv->unpaired_wait_count++;
                    audio_diag_report(priv);
                    vTaskDelay(1);
                    continue;
                }
                internal_audio_event_t rec_head = {0}, echo_head = {0};
                if (xQueuePeek(priv->echo_queue, &echo_head, 0) != pdPASS ||
                    xQueuePeek(priv->record_queue, &rec_head, 0) != pdPASS) {
                    priv->unpaired_wait_count++;
                    audio_diag_report(priv);
                    vTaskDelay(1);
                    continue;
                }
                if (echo_head.timestamp > rec_head.timestamp) {
                    uint64_t order_gap_us = echo_head.timestamp - rec_head.timestamp;
                    if (order_gap_us > priv->max_timestamp_order_gap_us) {
                        priv->max_timestamp_order_gap_us = order_gap_us;
                    }
                    if (order_gap_us >= AUDIO_TIMESTAMP_ORDER_RESYNC_US) {
                        priv->timestamp_order_resync_count++;
                    }
                    if (xQueueReceive(priv->record_queue, &rec_evt, 0) == pdPASS) {
                        priv->timestamp_order_drop_count++;
                    }
                    audio_diag_report(priv);
                    vTaskDelay(1);
                    continue;
                }
                if (xQueueReceive(priv->echo_queue, &echo_evt, pdMS_TO_TICKS(WAIT_DATA_TIMEOUT)) != pdPASS ||
                    xQueueReceive(priv->record_queue, &rec_evt, pdMS_TO_TICKS(WAIT_DATA_TIMEOUT)) != pdPASS) {
                    priv->unpaired_wait_count++;
                    audio_diag_report(priv);
                    vTaskDelay(1);
                    continue;
                }
                priv->paired_frame_count++;
                uint64_t gap_us = rec_evt.timestamp - echo_evt.timestamp;
                if (gap_us > AUDIO_TIMESTAMP_GAP_WARN_US) {
                    priv->timestamp_gap_count++;
                    if (gap_us > priv->max_timestamp_gap_us) {
                        priv->max_timestamp_gap_us = gap_us;
                    }
                }
            }
#endif

            if (priv->record_running
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
                && !priv->play_running
#endif
            ) {
                if (xQueueReceive(priv->record_queue, &rec_evt, pdMS_TO_TICKS(WAIT_DATA_TIMEOUT)) != pdPASS) {
                    audio_diag_report(priv);
                    continue;
                }
            }

            lisa_audio_event_t out_event = {
                .record_buffer = rec_evt.buffer,
                .record_samples = rec_evt.samples,
                .echo_buffer = echo_evt.buffer,
                .echo_samples = echo_evt.samples,
            };

            /* Dispatch the event (paired or single) */
            for (int i = 0; i < priv->observer_count; i++) {
                priv->observers[i].callback(&out_event, priv->observers[i].user_data);
            }
            

            audio_diag_report(priv);
        }
        /*waiting for running*/
        else {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
}

LISA_DEVICE_REGISTER_PM(audio0,
                        &audio_api,
                        &audio_priv,
                        NULL,
                        audio_init,
                        LISA_DEVICE_LEVEL_NORMAL,
                        CONFIG_LISA_AUDIO_INIT_PRIORITY,
                        LISA_AUDIO0_PM_OPS_PTR,
                        NULL);
