/*
 * Copyright (c) 2025, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "lisa_audio_arcs"
#include "lisa_log.h"

#include <string.h>
#include "lisa_audio.h"
#include "lisa_audio_internal.h"
#include "lisa_mem.h"

#if CONFIG_LISA_PM
#include "lisa_pm.h"
#endif

#define MAX_AUDIO_OBSERVERS 4
#define WAIT_DATA_TIMEOUT    (20)
#define DISPATCH_QUEUE_SIZE (CONFIG_LISA_AUDIO_RECORD_BUFFER_COUNT - 1)


// Observer for the unified callback
typedef struct {
    lisa_audio_callback_t callback;
    void *user_data;
    uint32_t generation;
} audio_observer_t;

typedef struct {
    audio_observer_t observers[MAX_AUDIO_OBSERVERS];
    uint8_t count;
    uint32_t generation;
} audio_observer_registry_t;

typedef struct {
    /* Driver sub-modules */
    lisa_audio_record_priv_t record;
    lisa_audio_play_priv_t play;

    /* Unified Dispatcher State */
    lisa_mutex_t *mutex;
    lisa_mutex_t *dispatch_mutex;
    TaskHandle_t dispatch_task;
    volatile bool dispatch_stop;
    volatile bool dispatch_exited;
    volatile bool deinit_pending;
    volatile bool resources_closing;
    volatile uint32_t api_users;

    /* Queues for pairing record and echo events */
    QueueHandle_t record_queue;
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
    QueueHandle_t echo_queue;
#endif

    /* Phase compensation (samples to skip) */
    lisa_audio_phase_compensation_t phase_comp;

    /* Unified Callback Observers */
    audio_observer_registry_t *observer_registry;

    /* Track which streams are active */
    bool record_running;
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
    bool play_running;
    uint32_t echo_drop_samples;
#endif
    uint32_t record_drop_samples;

    volatile uint32_t pending_record_drops;  // Number of record frames to drop for sync
    volatile uint32_t pending_echo_drops;    // Number of echo frames to drop for sync
} lisa_audio_priv_t;

static bool audio_api_enter(lisa_audio_priv_t *priv)
{
    bool entered = false;

    if (!priv) {
        return false;
    }

    taskENTER_CRITICAL();
    if (!priv->resources_closing && priv->mutex && priv->dispatch_mutex) {
        priv->api_users++;
        entered = true;
    }
    taskEXIT_CRITICAL();
    return entered;
}

static void audio_api_exit(lisa_audio_priv_t *priv)
{
    taskENTER_CRITICAL();
    if (priv->api_users > 0U) {
        priv->api_users--;
    }
    taskEXIT_CRITICAL();
}

static bool audio_resources_are_closing(lisa_audio_priv_t *priv)
{
    bool closing;

    taskENTER_CRITICAL();
    closing = priv->resources_closing;
    taskEXIT_CRITICAL();
    return closing;
}

static void audio_api_close_gate(lisa_audio_priv_t *priv)
{
    taskENTER_CRITICAL();
    priv->resources_closing = true;
    /* Wake a writer blocked on free/play queue retries.  The normal deinit
     * path owns DMA stop and resource release after api_users reaches zero. */
    priv->play.closing = true;
    priv->play.abort_requested = true;
    priv->play.write_generation++;
    taskEXIT_CRITICAL();
}

static void audio_api_wait_idle(lisa_audio_priv_t *priv)
{
    for (;;) {
        uint32_t users;

        taskENTER_CRITICAL();
        users = priv->api_users;
        taskEXIT_CRITICAL();
        if (users == 0U) {
            return;
        }
        vTaskDelay(1);
    }
}

static bool audio_dispatch_task_is_current(const lisa_audio_priv_t *priv)
{
    return priv && priv->dispatch_task != NULL &&
           priv->dispatch_task == xTaskGetCurrentTaskHandle();
}

static bool audio_dispatch_mutex_lock(lisa_mutex_t *mutex)
{
    return mutex != NULL && lisa_mutex_lock(mutex, -1) == LISA_OK;
}

static bool audio_dispatch_lock(lisa_audio_priv_t *priv, bool *in_dispatch_task)
{
    if (!priv || in_dispatch_task == NULL) {
        return false;
    }

    *in_dispatch_task = audio_dispatch_task_is_current(priv);
    if (*in_dispatch_task) {
        return true;
    }

    return audio_dispatch_mutex_lock(priv->dispatch_mutex);
}

static void audio_dispatch_unlock(lisa_audio_priv_t *priv, bool in_dispatch_task)
{
    if (!in_dispatch_task) {
        lisa_mutex_unlock(priv->dispatch_mutex);
    }
}

static int audio_record_config(lisa_device_t *dev, const lisa_audio_record_config_t *config)
{
    lisa_audio_priv_t *priv = (lisa_audio_priv_t *)dev->priv_data;
    if (!audio_api_enter(priv)) {
        return LISA_DEVICE_ERR_BUSY;
    }

    int ret = arcs_audio_record_config(&priv->record, config);
    audio_api_exit(priv);
    return ret;
}

static int audio_record_control(lisa_device_t *dev, uint32_t cmd, void *arg)
{
    lisa_audio_priv_t *priv = (lisa_audio_priv_t *)dev->priv_data;
    int ret;

    if (!audio_api_enter(priv)) {
        return LISA_DEVICE_ERR_BUSY;
    }

    if (cmd == LISA_AUDIO_IOCTL_RECORD_START || cmd == LISA_AUDIO_IOCTL_RECORD_STOP) {
        bool in_dispatch_task;
        if (!audio_dispatch_lock(priv, &in_dispatch_task)) {
            audio_api_exit(priv);
            return LISA_DEVICE_ERR_BUSY;
        }

        ret = arcs_audio_record_control(&priv->record, cmd, arg);
        if (ret == LISA_DEVICE_OK) {
            lisa_mutex_lock(priv->mutex, -1);
            if (cmd == LISA_AUDIO_IOCTL_RECORD_START) {
                /* Do not discard queued frames until the port accepted START. */
                if (priv->record_queue) {
                    xQueueReset(priv->record_queue);
                }
                priv->record_running = true;
                priv->record_drop_samples = 0;
                taskENTER_CRITICAL();
                priv->pending_record_drops = 0;
                taskEXIT_CRITICAL();
            } else {
                /* Publish the stopped state only after DMA stopped successfully. */
                priv->record_running = false;
                if (priv->record_queue) {
                    xQueueReset(priv->record_queue);
                }
            }
            lisa_mutex_unlock(priv->mutex);
        }
        audio_dispatch_unlock(priv, in_dispatch_task);
        audio_api_exit(priv);
        return ret;
    }

    ret = arcs_audio_record_control(&priv->record, cmd, arg);
    audio_api_exit(priv);
    return ret;
}

static int audio_play_config(lisa_device_t *dev, const lisa_audio_play_config_t *config)
{
    lisa_audio_priv_t *priv = (lisa_audio_priv_t *)dev->priv_data;
    if (!audio_api_enter(priv)) {
        return LISA_DEVICE_ERR_BUSY;
    }

    int ret = arcs_audio_play_config(&priv->play, config);
    audio_api_exit(priv);
    return ret;
}

static int audio_play_write(lisa_device_t *dev, const void *buffer, uint32_t samples)
{
    lisa_audio_priv_t *priv = (lisa_audio_priv_t *)dev->priv_data;
    if (!audio_api_enter(priv)) {
        return LISA_DEVICE_ERR_BUSY;
    }

    int ret = arcs_audio_play_write(&priv->play, buffer, samples);
    audio_api_exit(priv);
    return ret;
}

static int audio_play_get_buffer(lisa_device_t *dev, void **buffer, uint32_t timeout_ms)
{
    if (buffer == NULL) {
        return LISA_DEVICE_ERR_INVALID;
    }
    *buffer = NULL;

    lisa_audio_priv_t *priv = (lisa_audio_priv_t *)dev->priv_data;
    if (!audio_api_enter(priv)) {
        return LISA_DEVICE_ERR_BUSY;
    }

    int ret;
    if (timeout_ms == UINT32_MAX) {
        ret = 0;
        while (!audio_resources_are_closing(priv) && ret == 0) {
            ret = arcs_audio_play_get_buffer(&priv->play, buffer, 50U);
        }
    } else {
        ret = arcs_audio_play_get_buffer(&priv->play, buffer, timeout_ms);
    }

    if (audio_resources_are_closing(priv)) {
        if (ret > 0 && *buffer != NULL) {
            int release_ret = arcs_audio_play_release_buffer(&priv->play, *buffer);
            if (release_ret != LISA_DEVICE_OK) {
                LISA_LOGE(LOG_TAG, "failed to return play buffer while closing: %d", release_ret);
            }
        }
        *buffer = NULL;
        ret = LISA_DEVICE_ERR_BUSY;
    }

    audio_api_exit(priv);
    return ret;
}

static int audio_play_control(lisa_device_t *dev, uint32_t cmd, void *arg)
{
    lisa_audio_priv_t *priv = (lisa_audio_priv_t *)dev->priv_data;
    int ret;

    if (!audio_api_enter(priv)) {
        return LISA_DEVICE_ERR_BUSY;
    }

#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
    if (cmd == LISA_AUDIO_IOCTL_PLAY_START || cmd == LISA_AUDIO_IOCTL_PLAY_STOP) {
        bool in_dispatch_task;
        if (!audio_dispatch_lock(priv, &in_dispatch_task)) {
            audio_api_exit(priv);
            return LISA_DEVICE_ERR_BUSY;
        }

        ret = arcs_audio_play_control(&priv->play, cmd, arg);
        if (ret == LISA_DEVICE_OK) {
            lisa_mutex_lock(priv->mutex, -1);
            if (cmd == LISA_AUDIO_IOCTL_PLAY_START) {
                /* Do not discard queued echo frames until START succeeds. */
                if (priv->echo_queue) {
                    xQueueReset(priv->echo_queue);
                }
                priv->play_running = true;
                priv->echo_drop_samples = 0;
                taskENTER_CRITICAL();
                priv->pending_echo_drops = 0;
                taskEXIT_CRITICAL();
            } else {
                /* Keep the PM-visible state running until DAC stop succeeds. */
                priv->play_running = false;
                if (priv->echo_queue) {
                    xQueueReset(priv->echo_queue);
                }
            }
            lisa_mutex_unlock(priv->mutex);
        }
        audio_dispatch_unlock(priv, in_dispatch_task);
        audio_api_exit(priv);
        return ret;
    }
#endif

    ret = arcs_audio_play_control(&priv->play, cmd, arg);
    audio_api_exit(priv);
    return ret;
}

static int audio_ioctl(lisa_device_t *dev, uint8_t cmd, void *arg)
{
    lisa_audio_priv_t *priv = (lisa_audio_priv_t *)dev->priv_data;
    int ret = LISA_DEVICE_OK;

    if (!audio_api_enter(priv)) {
        return LISA_DEVICE_ERR_BUSY;
    }

    switch (cmd) {
        case LISA_AUDIO_IOCTL_SET_PHASE_COMPENSATION:
            if (!arg) {
                ret = LISA_DEVICE_ERR_INVALID;
                break;
            }
            lisa_mutex_lock(priv->mutex, -1);
            priv->phase_comp = *(lisa_audio_phase_compensation_t *)arg;
            priv->record_drop_samples = 0;
            taskENTER_CRITICAL();
            priv->pending_record_drops = 0;
            taskEXIT_CRITICAL();
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
            priv->echo_drop_samples = 0;
            taskENTER_CRITICAL();
            priv->pending_echo_drops = 0;
            taskEXIT_CRITICAL();
#endif
            lisa_mutex_unlock(priv->mutex);
            break;

        case LISA_AUDIO_IOCTL_GET_PHASE_COMPENSATION:
            if (!arg) {
                ret = LISA_DEVICE_ERR_INVALID;
                break;
            }
            lisa_mutex_lock(priv->mutex, -1);
            *(lisa_audio_phase_compensation_t *)arg = priv->phase_comp;
            lisa_mutex_unlock(priv->mutex);
            break;

        case LISA_AUDIO_IOCTL_PLAY_GET_STATUS:
            ret = arcs_audio_play_control(&priv->play, cmd, arg);
            break;

        default:
            ret = LISA_DEVICE_ERR_NOT_SUPPORT;
            break;
    }

    audio_api_exit(priv);
    return ret;
}

static void audio_dispatch_thread(void *arg);

static int audio_register_callback(lisa_device_t *dev, lisa_audio_callback_t callback, void *user_data)
{
    lisa_audio_priv_t *priv = (lisa_audio_priv_t *)dev->priv_data;

    if (callback == NULL) {
        return LISA_DEVICE_ERR_INVALID;
    }
    if (!audio_api_enter(priv)) {
        return LISA_DEVICE_ERR_BUSY;
    }
    lisa_mutex_lock(priv->mutex, -1);

    audio_observer_registry_t *registry = priv->observer_registry;
    if (registry == NULL) {
        lisa_mutex_unlock(priv->mutex);
        audio_api_exit(priv);
        return LISA_DEVICE_ERR_INIT_FAIL;
    }

    if (registry->count >= MAX_AUDIO_OBSERVERS) {
        lisa_mutex_unlock(priv->mutex);
        audio_api_exit(priv);
        return LISA_DEVICE_ERR_NO_MEM;
    }

    for (int i = 0; i < registry->count; i++) {
        if (registry->observers[i].callback == callback) {
            lisa_mutex_unlock(priv->mutex);
            audio_api_exit(priv);
            return LISA_DEVICE_OK;
        }
    }

    registry->observers[registry->count].callback = callback;
    registry->observers[registry->count].user_data = user_data;
    if (++registry->generation == 0U) {
        registry->generation = 1U;
    }
    registry->observers[registry->count].generation = registry->generation;
    registry->count++;

    lisa_mutex_unlock(priv->mutex);
    audio_api_exit(priv);
    return LISA_DEVICE_OK;
}

static int audio_unregister_callback(lisa_device_t *dev, lisa_audio_callback_t callback)
{
    lisa_audio_priv_t *priv = (lisa_audio_priv_t *)dev->priv_data;

    if (callback == NULL) {
        return LISA_DEVICE_ERR_INVALID;
    }
    if (!audio_api_enter(priv)) {
        return LISA_DEVICE_ERR_BUSY;
    }

    /* The dispatcher holds this lock while invoking the copied observer list.
     * Waiting here prevents a caller from freeing user_data while an old
     * snapshot is still running.  A callback may unregister itself; in that
     * case the dispatcher already owns the lock and will finish this call. */
    bool in_dispatch_task = (priv->dispatch_task == xTaskGetCurrentTaskHandle());
    if (!in_dispatch_task) {
        lisa_mutex_lock(priv->dispatch_mutex, -1);
    }
    lisa_mutex_lock(priv->mutex, -1);

    audio_observer_registry_t *registry = priv->observer_registry;
    if (registry == NULL) {
        lisa_mutex_unlock(priv->mutex);
        if (!in_dispatch_task) {
            lisa_mutex_unlock(priv->dispatch_mutex);
        }
        audio_api_exit(priv);
        return LISA_DEVICE_ERR_BUSY;
    }

    int pos = -1;
    for (int i = 0; i < registry->count; i++) {
        if (registry->observers[i].callback == callback) {
            pos = i;
            break;
        }
    }

    if (pos != -1) {
        for (int i = pos; i < registry->count - 1; i++) {
            registry->observers[i] = registry->observers[i + 1];
        }
        registry->count--;
    }

    lisa_mutex_unlock(priv->mutex);
    if (!in_dispatch_task) {
        lisa_mutex_unlock(priv->dispatch_mutex);
    }
    audio_api_exit(priv);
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
static int arcs_audio_finish_deinit(lisa_audio_priv_t *priv);

/* Consume the requested number of leading samples without dropping the rest of the DMA block. */
static bool audio_consume_phase_skip(internal_audio_event_t *event,
                                     uint16_t target,
                                     uint32_t *dropped)
{
    if (!event || !event->buffer || event->samples == 0 || *dropped >= target) {
        return false;
    }

    uint32_t remaining = (uint32_t)target - *dropped;
    if (remaining >= event->samples) {
        *dropped += event->samples;
        return true;
    }

    event->buffer = (uint8_t *)event->buffer + remaining * sizeof(int16_t);
    event->samples -= remaining;
    *dropped = target;
    return false;
}

int audio_submit_event_from_isr(internal_audio_event_t *event)
{
    int ret = 0;
    if (!event) return LISA_DEVICE_ERR_INVALID;
    if (audio_priv.resources_closing) return LISA_DEVICE_ERR_BUSY;

    BaseType_t yield = pdFALSE;
    /* Select target queue and skip counter based on event type */
    if (event->type == AUDIO_EVENT_TYPE_RECORD) {
        if (audio_priv.record_queue == NULL) {
            return LISA_DEVICE_ERR_BUSY;
        }
        
        UBaseType_t critical_status = taskENTER_CRITICAL_FROM_ISR();
        bool drop_pending = audio_priv.pending_record_drops > 0U;
        if (drop_pending) {
            audio_priv.pending_record_drops--;
        }
        taskEXIT_CRITICAL_FROM_ISR(critical_status);
        if (drop_pending) {
            return 0;
        }

        if (audio_consume_phase_skip(event,
                                     audio_priv.phase_comp.record_skip_samples,
                                     &audio_priv.record_drop_samples)) {
            return 0;
        }
        /* Send to target queue */
        if (xQueueSendFromISR(audio_priv.record_queue, event, &yield) != pdPASS) {
            /* Queue full - frame dropped. */
            critical_status = taskENTER_CRITICAL_FROM_ISR();
            audio_priv.pending_record_drops++;
            taskEXIT_CRITICAL_FROM_ISR(critical_status);
            ret = LISA_DEVICE_ERR_NO_MEM;
        }
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
    } else if (event->type == AUDIO_EVENT_TYPE_ECHO) {
        if (audio_priv.echo_queue == NULL) {
            return LISA_DEVICE_ERR_BUSY;
        }

        UBaseType_t critical_status = taskENTER_CRITICAL_FROM_ISR();
        bool drop_pending = audio_priv.pending_echo_drops > 0U;
        if (drop_pending) {
            audio_priv.pending_echo_drops--;
        }
        taskEXIT_CRITICAL_FROM_ISR(critical_status);
        if (drop_pending) {
            return 0;
        }

        if (audio_consume_phase_skip(event,
                                     audio_priv.phase_comp.echo_skip_samples,
                                     &audio_priv.echo_drop_samples)) {
            return 0;
        }

        /* Send to target queue */
        if (xQueueSendFromISR(audio_priv.echo_queue, event, &yield) != pdPASS) {
            /* Queue full - frame dropped. */
            critical_status = taskENTER_CRITICAL_FROM_ISR();
            audio_priv.pending_echo_drops++;
            taskEXIT_CRITICAL_FROM_ISR(critical_status);
            ret = LISA_DEVICE_ERR_NO_MEM;
        }
#endif
    }

    portYIELD_FROM_ISR(yield);

    return ret;
}


/*
 * Stop the dispatcher synchronously unless called by the dispatcher itself.
 * A callback may request device destruction; waiting in that context would
 * deadlock, while freeing resources immediately would create a use-after-free.
 * The dispatcher completes the deferred teardown after its callback returns.
 */
static bool arcs_audio_stop_dispatch_task(lisa_audio_priv_t *priv)
{
    if (!priv || !priv->dispatch_task) {
        return true;
    }

    if (audio_dispatch_task_is_current(priv)) {
        priv->dispatch_stop = true;
        priv->deinit_pending = true;
        return false;
    }

    priv->dispatch_stop = true;
    while (!priv->dispatch_exited) {
        vTaskDelay(1);
    }
    priv->dispatch_task = NULL;
    return true;
}

static void arcs_audio_release_dispatch_resources_stopped(lisa_audio_priv_t *priv)
{
    if (priv->record_queue) {
        vQueueDelete(priv->record_queue);
        priv->record_queue = NULL;
    }
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
    if (priv->echo_queue) {
        vQueueDelete(priv->echo_queue);
        priv->echo_queue = NULL;
    }
#endif
    if (priv->observer_registry) {
        lisa_mem_free(priv->observer_registry);
        priv->observer_registry = NULL;
    }
    if (priv->dispatch_mutex) {
        lisa_mutex_delete(priv->dispatch_mutex);
        priv->dispatch_mutex = NULL;
    }
    if (priv->mutex) {
        lisa_mutex_delete(priv->mutex);
        priv->mutex = NULL;
    }
}

static void arcs_audio_release_dispatch_resources(lisa_audio_priv_t *priv)
{
    if (!arcs_audio_stop_dispatch_task(priv)) {
        return;
    }
    arcs_audio_release_dispatch_resources_stopped(priv);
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
static int arcs_audio_init_resources(lisa_audio_priv_t *priv)
{
    priv->dispatch_stop = false;
    priv->dispatch_exited = false;
    priv->deinit_pending = false;
    priv->mutex = lisa_mutex_create();
    if (!priv->mutex) {
        return LISA_DEVICE_ERR_INIT_FAIL;
    }
    priv->dispatch_mutex = lisa_mutex_create();
    if (!priv->dispatch_mutex) {
        arcs_audio_release_dispatch_resources(priv);
        return LISA_DEVICE_ERR_INIT_FAIL;
    }
    priv->observer_registry = lisa_mem_calloc(1, sizeof(*priv->observer_registry));
    if (!priv->observer_registry) {
        arcs_audio_release_dispatch_resources(priv);
        return LISA_DEVICE_ERR_NO_MEM;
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
        arcs_audio_release_dispatch_resources(priv);
        return LISA_DEVICE_ERR_NO_MEM;
    }

    if (xTaskCreate(audio_dispatch_thread, "audio_dispatch",
                    CONFIG_LISA_AUDIO_DISPATCH_TASK_STACK_SIZE / sizeof(StackType_t),
                    priv,
                    configMAX_PRIORITIES - CONFIG_LISA_AUDIO_DISPATCH_TASK_PRIORITY - 1,
                    &priv->dispatch_task) != pdPASS) {
        arcs_audio_release_dispatch_resources(priv);
        return LISA_DEVICE_ERR_INIT_FAIL;
    }

    int ret = arcs_audio_record_init(&priv->record);
    if (ret != LISA_DEVICE_OK) {
        arcs_audio_release_dispatch_resources(priv);
        return ret;
    }

    ret = arcs_audio_play_init(&priv->play);
    if (ret != LISA_DEVICE_OK) {
        (void)arcs_audio_record_deinit(&priv->record);
        arcs_audio_release_dispatch_resources(priv);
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
static int arcs_audio_init_hw(lisa_audio_priv_t *priv)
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

    return LISA_DEVICE_OK;
}

static int audio_init(void)
{
    if (audio_priv.deinit_pending && audio_priv.dispatch_exited &&
        audio_priv.dispatch_task == NULL) {
        int ret = arcs_audio_finish_deinit(&audio_priv);
        if (ret != LISA_DEVICE_OK) {
            return ret;
        }
        memset(&audio_priv, 0, sizeof(audio_priv));
    }

    /* A callback-triggered destroy is completed by the dispatcher after the
     * callback returns.  Do not memset/reinitialize resources in that window. */
    if (audio_priv.deinit_pending || audio_priv.dispatch_task || audio_priv.mutex) {
        LISA_LOGW(LOG_TAG, "audio init deferred teardown still pending");
        return LISA_DEVICE_ERR_TIMEOUT;
    }

    memset(&audio_priv, 0, sizeof(audio_priv));
    audio_priv.resources_closing = true;

    int ret = arcs_audio_init_resources(&audio_priv);
    if (ret != LISA_DEVICE_OK) {
        return ret;
    }

    ret = arcs_audio_init_hw(&audio_priv);
    if (ret != LISA_DEVICE_OK) {
        int init_ret = ret;

        if (!arcs_audio_stop_dispatch_task(&audio_priv)) {
            return init_ret;
        }
        ret = arcs_audio_finish_deinit(&audio_priv);
        return ret == LISA_DEVICE_OK ? init_ret : ret;
    }

    taskENTER_CRITICAL();
    audio_priv.resources_closing = false;
    taskEXIT_CRITICAL();
    return LISA_DEVICE_OK;
}

/**
 * @brief 停止并释放 audio0 设备的全部软硬件资源，恢复芯片上电初始状态
 *
 * 由 lisa_device_destroy() 调用。释放顺序与 arcs_audio_init_resources 申请顺序相反：
 *   1) 请求 dispatch 线程退出并等待其离开队列/回调访问；
 *   2) 反初始化 play / record 子模块（HAL 下电 + 运行期 OS/堆资源释放）；
 *   3) 删除顶层 record_queue / echo_queue / mutex；
 *   4) memset 整个顶层 priv，回到 audio_init 之前的零初值。
 *
 * 约定：调用方需保证此时录/放已停止、无并发业务在使用本设备（与初始化路径一致）。
 */
static int arcs_audio_finish_deinit(lisa_audio_priv_t *priv)
{
    /* No new public API can enter after resources_closing is published.  Wait
     * for calls that already own a reference before deleting their resources. */
    audio_api_wait_idle(priv);

    /* The dispatcher has already stopped (or is executing this after exit). */
    int ret = arcs_audio_play_deinit(&priv->play);
    if (ret != LISA_DEVICE_OK) {
        return ret;
    }

    ret = arcs_audio_record_deinit(&priv->record);
    if (ret != LISA_DEVICE_OK) {
        return ret;
    }

    arcs_audio_release_dispatch_resources_stopped(priv);
    return LISA_DEVICE_OK;
}

static int audio_deinit(void)
{
    lisa_audio_priv_t *priv = &audio_priv;

    /* Reject late register/unregister/control/write calls before stopping the
     * dispatcher.  Existing calls retain an api_users reference until return. */
    audio_api_close_gate(priv);

    /* Another context may have requested deferred teardown from a callback.
     * Let the dispatcher own the final release instead of racing it. */
    if (priv->deinit_pending && !audio_dispatch_task_is_current(priv)) {
        while (!priv->dispatch_exited) {
            vTaskDelay(1);
        }
        /* The dispatcher normally completes teardown before publishing
         * dispatch_exited.  Retry only when it left deinit_pending set after
         * a lower-layer failure; otherwise a second destroy would deinit the
         * ADC/DAC twice. */
        if (priv->deinit_pending) {
            int ret = arcs_audio_finish_deinit(priv);
            if (ret != LISA_DEVICE_OK) {
                return ret;
            }
        }
        memset(priv, 0, sizeof(*priv));
        return LISA_DEVICE_OK;
    }

    /* 1) 请求 dispatch 线程退出并等待其离开回调/队列访问，再释放资源。 */
    if (!arcs_audio_stop_dispatch_task(priv)) {
        LISA_LOGW(LOG_TAG, "audio deinit deferred from dispatch callback");
        /* lisa_device_destroy() has no asynchronous completion result and
         * always transitions the device to UNINITIALIZED.  The dispatcher
         * owns teardown from here; audio_init() rejects reinit until it has
         * finished (or retries a failed deferred teardown). */
        return LISA_DEVICE_OK;
    }

    /* 2) 反初始化子模块并删除顶层 OS 资源 */
    int ret = arcs_audio_finish_deinit(priv);
    if (ret != LISA_DEVICE_OK) {
        priv->deinit_pending = true;
        return ret;
    }
    memset(priv, 0, sizeof(*priv));

    return LISA_DEVICE_OK;
}

#if CONFIG_LISA_PM
/* ===== System PM 回调 =====
 *
 * 本驱动采用“睡前 destroy / 唤醒后 reinit”模型：应用在正常任务上下文中睡眠前调
 * lisa_device_destroy(audio0) 释放全部软硬件资源，唤醒后在 PM after_wake 回调中调
 * lisa_device_reinit(audio0) 重建到 audio_init 后的状态。因此 prepare_suspend /
 * resume_restore 不再需要（原先它们只做字段清零 / arcs_audio_init_hw，已被
 * destroy/reinit 覆盖，且二者运行于 HAL __disable_irq() 临界区无法做重活）。
 *
 * 仅保留 check_idle：在 AUTO_LIGHT_SLEEP 策略下，录/放运行中（DMA 搬运 DAC/ADC）
 * 阻止系统自动进入轻睡眠。只读 priv 运行标记，不取 mutex / 不读 HAL。
 */
static int32_t arcs_audio_pm_check_idle(void *ctx)
{
    lisa_audio_priv_t *priv = (lisa_audio_priv_t *)ctx;
    if (priv == NULL) {
        return 0; /* 未知上下文时禁止睡眠，避免设备状态不明 */
    }
    /* Teardown is not complete until DMA, callbacks, and dispatch exit finish. */
    if (priv->resources_closing || priv->deinit_pending || priv->dispatch_stop) {
        return 0;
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

static const lisa_pm_system_ops_t arcs_audio_pm_ops = {
    .check_idle      = arcs_audio_pm_check_idle,
    .prepare_suspend = NULL,
    .resume_restore  = NULL,
};
#endif /* CONFIG_LISA_PM */

static bool audio_dispatch_get_running(lisa_audio_priv_t *priv,
                                       bool *record_running,
                                       bool *play_running)
{
    if (!priv || audio_resources_are_closing(priv) || !priv->mutex ||
        !audio_dispatch_mutex_lock(priv->mutex)) {
        return false;
    }
    *record_running = priv->record_running;
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
    *play_running = priv->play_running;
    /* Natural DAC completion sets the port state IDLE while the public flag
     * remains set until PLAY_STOP.  There is no echo stream to pair then. */
    if (*play_running && priv->play.state == PLAY_STATE_IDLE) {
        *play_running = false;
    }
#else
    (void)play_running;
#endif
    lisa_mutex_unlock(priv->mutex);
    return true;
}

static bool audio_dispatch_observer_registered(lisa_audio_priv_t *priv,
                                                const audio_observer_t *observer)
{
    bool registered = false;

    if (!priv || audio_resources_are_closing(priv) || !priv->mutex ||
        !audio_dispatch_mutex_lock(priv->mutex)) {
        return false;
    }
    audio_observer_registry_t *registry = priv->observer_registry;
    if (registry != NULL) {
        for (uint8_t i = 0; i < registry->count; i++) {
            if (registry->observers[i].callback == observer->callback &&
                registry->observers[i].user_data == observer->user_data &&
                registry->observers[i].generation == observer->generation) {
                registered = true;
                break;
            }
        }
    }
    lisa_mutex_unlock(priv->mutex);
    return registered;
}

static void audio_dispatch_emit(lisa_audio_priv_t *priv,
                                internal_audio_event_t *rec_evt,
                                internal_audio_event_t *echo_evt)
{
    audio_observer_t observers[MAX_AUDIO_OBSERVERS];
    uint8_t observer_count;
    lisa_audio_event_t out_event;

    /* Serialize the complete snapshot/callback batch with control and
     * unregister operations.  The dispatcher itself never reacquires this
     * mutex through audio_dispatch_lock(). */
    if (!priv || audio_resources_are_closing(priv) ||
        !priv->dispatch_mutex || !priv->mutex ||
        !audio_dispatch_mutex_lock(priv->dispatch_mutex)) {
        return;
    }
    if (!audio_dispatch_mutex_lock(priv->mutex)) {
        lisa_mutex_unlock(priv->dispatch_mutex);
        return;
    }
    if (!priv->record_running) {
        memset(rec_evt, 0, sizeof(*rec_evt));
    }
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
    if (!priv->play_running) {
        memset(echo_evt, 0, sizeof(*echo_evt));
    }
#endif

    if (rec_evt->buffer == NULL && echo_evt->buffer == NULL) {
        lisa_mutex_unlock(priv->mutex);
        lisa_mutex_unlock(priv->dispatch_mutex);
        return;
    }

    out_event.record_buffer = rec_evt->buffer;
    out_event.record_samples = rec_evt->samples;
    out_event.echo_buffer = echo_evt->buffer;
    out_event.echo_samples = echo_evt->samples;
    audio_observer_registry_t *registry = priv->observer_registry;
    observer_count = registry != NULL ? registry->count : 0U;
    if (observer_count > 0U) {
        memcpy(observers, registry->observers,
               observer_count * sizeof(observers[0]));
    }
    lisa_mutex_unlock(priv->mutex);

    for (uint8_t i = 0; i < observer_count; i++) {
        if (priv->deinit_pending || priv->dispatch_stop) {
            break;
        }
        if (audio_dispatch_observer_registered(priv, &observers[i]) &&
            observers[i].callback != NULL) {
            observers[i].callback(&out_event, observers[i].user_data);
        }
    }
    lisa_mutex_unlock(priv->dispatch_mutex);
}

static void audio_dispatch_thread(void *arg)
{
    lisa_audio_priv_t *priv = (lisa_audio_priv_t *)arg;

    while (!priv->dispatch_stop) {
        internal_audio_event_t rec_evt = {0}, echo_evt = {0};
        bool record_running;
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
        bool play_running;
#endif

        if (!audio_dispatch_get_running(priv, &record_running,
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
                                   &play_running
#else
                                   NULL
#endif
        )) {
            /* resources_closing is also held briefly during audio_init()
             * while the dispatcher is being brought up.  Only explicit
             * stop/deferred teardown means the task should exit. */
            if (priv->dispatch_stop || priv->deinit_pending) {
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(1));
            continue;
        }

        if (record_running
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
            || play_running
#endif
        ) {
            if (record_running &&
                pdPASS != xQueueReceive(priv->record_queue, &rec_evt,
                                        pdMS_TO_TICKS(WAIT_DATA_TIMEOUT))) {
                continue;
            }
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
            if (play_running &&
                pdPASS != xQueueReceive(priv->echo_queue, &echo_evt,
                                        pdMS_TO_TICKS(WAIT_DATA_TIMEOUT))) {
                continue;
            }
#endif
            if (!priv->dispatch_stop) {
                audio_dispatch_emit(priv, &rec_evt, &echo_evt);
            }
        } else {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }

    if (priv->deinit_pending) {
        int ret = arcs_audio_finish_deinit(priv);
        if (ret == LISA_DEVICE_OK) {
            priv->deinit_pending = false;
        } else {
            LISA_LOGE(LOG_TAG, "deferred audio deinit failed: %d", ret);
        }
    }
    /* Keep the task handle visible until every resource is released. */
    priv->dispatch_task = NULL;
    /* Set this only after deferred resource release, so another deinit caller
     * never mistakes a still-running teardown for a completed one. */
    priv->dispatch_exited = true;
    LISA_LOGI(LOG_TAG, "audio dispatch task exited");
    vTaskDelete(NULL);
}

LISA_DEVICE_REGISTER_DEINIT(audio0,
                            &audio_api,
                            &audio_priv,
                            NULL,
                            audio_init,
                            audio_deinit,
                            LISA_DEVICE_LEVEL_NORMAL,
                            CONFIG_LISA_AUDIO_INIT_PRIORITY);

#if CONFIG_LISA_PM
LISA_DEVICE_PM_ATTACH(audio0, &arcs_audio_pm_ops, NULL, &audio_priv);
#endif
