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
#include "lisa_audio_pairing.h"
#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
#include "lisa_audio_diag.h"
#endif

#if CONFIG_LISA_PM
#include "lisa_pm.h"
#endif

#define MAX_AUDIO_OBSERVERS 4
#define WAIT_DATA_TIMEOUT    (20)
#define DISPATCH_QUEUE_SIZE CONFIG_LISA_AUDIO_RECORD_BUFFER_COUNT
#define AUDIO_DISPATCH_QUIESCED_BIT ((EventBits_t)(1U << 0))
#define AUDIO_PLAY_API_IDLE_BIT ((EventBits_t)(1U << 1))
#define AUDIO_DISPATCH_QUIESCE_TIMEOUT_MS (1000U)
#define AUDIO_RECOVERY_RETRY_DELAY_MS (10U)
#define AUDIO_PAIR_STALL_TIMEOUT_MS (64U)
#define AUDIO_PAIR_STALL_POLL_MS (16U)
#if defined(CONFIG_LISA_AUDIO_DIAGNOSTICS)
#define AUDIO_DIAG_PERIOD_MS (1000U)
#define AUDIO_TIMESTAMP_GAP_WARN_US (5000ULL)
#endif
#define AUDIO_RECORD_ECHO_FIXED_WINDOW_US (16000ULL)
#define AUDIO_AEC_REQUIRED_EXTRA_ECHO_LEAD_US (16000ULL)
#define AUDIO_TIMESTAMP_ORDER_RESYNC_US (AUDIO_RECORD_ECHO_FIXED_WINDOW_US + AUDIO_AEC_REQUIRED_EXTRA_ECHO_LEAD_US)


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
    EventGroupHandle_t dispatch_state;
    volatile bool dispatch_quiesce_requested;
    volatile bool play_api_blocked;
    volatile uint32_t play_api_active_calls;
    bool recovery_active;
    bool recovery_record_restart_required;
    bool recovery_play_restart_required;
    uint32_t recovery_retry_count;
    volatile uint32_t recovery_reasons;
    lisa_audio_pair_wait_tracker_t pair_wait_tracker;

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
    volatile bool record_running;
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
    volatile bool play_running;
    uint32_t echo_drop_samples;
#endif
    uint32_t record_drop_samples;

#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
    uint32_t diag_run_epoch;
#endif
#if defined(CONFIG_LISA_AUDIO_DIAGNOSTICS)
    volatile uint32_t record_queue_full_count;
    volatile uint32_t echo_queue_full_count;
    volatile uint32_t paired_frame_count;
    volatile uint32_t timestamp_gap_count;
    volatile uint64_t max_timestamp_gap_us;
    volatile uint32_t timestamp_order_drop_count;
    volatile uint32_t timestamp_phase_echo_drop_count;
    volatile uint32_t timestamp_stale_echo_drop_count;
    volatile uint32_t timestamp_order_resync_count;
    volatile uint64_t max_timestamp_order_gap_us;
    volatile uint32_t unpaired_wait_count;
    volatile uint32_t record_ready_high_water;
    volatile uint32_t echo_ready_high_water;
#endif
} lisa_audio_priv_t;

static inline void audio_dispatch_wakeup(void);

static int audio_play_api_enter(lisa_audio_priv_t *priv,
                                const void *borrowed_return)
{
    lisa_mutex_lock(priv->mutex, -1);
    bool returning_borrowed =
        borrowed_return != NULL &&
        arcs_audio_play_is_borrowed_buffer(&priv->play, borrowed_return);
    /* BUSY leaves a borrowed buffer owned by the caller for a later retry. */
    if (priv->dispatch_quiesce_requested ||
        (priv->play_api_blocked && !returning_borrowed)) {
        lisa_mutex_unlock(priv->mutex);
        return LISA_DEVICE_ERR_BUSY;
    }

    if (priv->play_api_active_calls++ == 0) {
        xEventGroupClearBits(priv->dispatch_state, AUDIO_PLAY_API_IDLE_BIT);
    }
    lisa_mutex_unlock(priv->mutex);
    return LISA_DEVICE_OK;
}

static void audio_play_api_exit(lisa_audio_priv_t *priv)
{
    lisa_mutex_lock(priv->mutex, -1);
    if (priv->play_api_active_calls > 0 &&
        --priv->play_api_active_calls == 0) {
        xEventGroupSetBits(priv->dispatch_state, AUDIO_PLAY_API_IDLE_BIT);
    }
    lisa_mutex_unlock(priv->mutex);
}

static void audio_drain_record_ready(lisa_audio_priv_t *priv)
{
    internal_audio_event_t event;
    while (xQueueReceive(priv->record_queue, &event, 0) == pdPASS) {
        if (arcs_audio_record_mark_reading(&priv->record, event.buffer)) {
            (void)arcs_audio_record_release_buffer(&priv->record, event.buffer);
        }
    }
}

#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
static void audio_drain_echo_ready(lisa_audio_priv_t *priv)
{
    internal_audio_event_t event;
    while (xQueueReceive(priv->echo_queue, &event, 0) == pdPASS) {
        if (arcs_audio_echo_mark_reading(&priv->play, event.buffer)) {
            (void)arcs_audio_echo_release_buffer(&priv->play, event.buffer);
        }
    }
}
#endif

static void audio_drain_all_ready(lisa_audio_priv_t *priv)
{
    audio_drain_record_ready(priv);
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
    audio_drain_echo_ready(priv);
#endif
}

static int audio_dispatch_request_quiesce(lisa_audio_priv_t *priv,
                                          bool stop_record,
                                          bool stop_play)
{
    if (xTaskGetCurrentTaskHandle() == priv->dispatch_task) {
        return LISA_DEVICE_ERR_BUSY;
    }

    lisa_mutex_lock(priv->mutex, -1);
    if (priv->recovery_active || priv->dispatch_quiesce_requested) {
        lisa_mutex_unlock(priv->mutex);
        return LISA_DEVICE_ERR_BUSY;
    }
    if (stop_play && arcs_audio_play_has_outstanding_borrow(&priv->play)) {
        lisa_mutex_unlock(priv->mutex);
        return LISA_DEVICE_ERR_BUSY;
    }

    xEventGroupClearBits(priv->dispatch_state,
                         AUDIO_DISPATCH_QUIESCED_BIT |
                             AUDIO_PLAY_API_IDLE_BIT);
    priv->dispatch_quiesce_requested = true;
    if (stop_record) {
        priv->record_running = false;
    }
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
    if (stop_play) {
        priv->play_running = false;
    }
#else
    (void)stop_play;
#endif
    if (stop_play) {
        priv->play_api_blocked = true;
        priv->play.producer_blocked = true;
        if (priv->play_api_active_calls == 0) {
            xEventGroupSetBits(priv->dispatch_state,
                               AUDIO_PLAY_API_IDLE_BIT);
        }
    }
    lisa_mutex_unlock(priv->mutex);
    audio_dispatch_wakeup();
    return LISA_DEVICE_OK;
}

static int audio_dispatch_wait_quiesced(lisa_audio_priv_t *priv)
{
    EventBits_t required_bits = AUDIO_DISPATCH_QUIESCED_BIT;
    if (priv->play_api_blocked) {
        required_bits |= AUDIO_PLAY_API_IDLE_BIT;
    }
    EventBits_t bits = xEventGroupWaitBits(
        priv->dispatch_state, required_bits,
        pdFALSE, pdTRUE, pdMS_TO_TICKS(AUDIO_DISPATCH_QUIESCE_TIMEOUT_MS));
    return (bits & required_bits) == required_bits
               ? LISA_DEVICE_OK
               : LISA_DEVICE_ERR_TIMEOUT;
}

static int audio_play_api_wait_idle(lisa_audio_priv_t *priv)
{
    EventBits_t bits = xEventGroupWaitBits(
        priv->dispatch_state, AUDIO_PLAY_API_IDLE_BIT,
        pdFALSE, pdTRUE, pdMS_TO_TICKS(AUDIO_DISPATCH_QUIESCE_TIMEOUT_MS));
    return (bits & AUDIO_PLAY_API_IDLE_BIT) != 0
               ? LISA_DEVICE_OK
               : LISA_DEVICE_ERR_TIMEOUT;
}

static void audio_dispatch_resume(lisa_audio_priv_t *priv)
{
    lisa_mutex_lock(priv->mutex, -1);
    priv->recovery_active = false;
    priv->dispatch_quiesce_requested = false;
    priv->play_api_blocked = false;
    priv->play.producer_blocked = false;
    xEventGroupClearBits(priv->dispatch_state,
                         AUDIO_DISPATCH_QUIESCED_BIT |
                             AUDIO_PLAY_API_IDLE_BIT);
    lisa_mutex_unlock(priv->mutex);
    audio_dispatch_wakeup();
}

static void audio_dispatch_resume_recovery(lisa_audio_priv_t *priv)
{
    lisa_mutex_lock(priv->mutex, -1);
    priv->dispatch_quiesce_requested = false;
    xEventGroupClearBits(priv->dispatch_state,
                         AUDIO_DISPATCH_QUIESCED_BIT);
    lisa_mutex_unlock(priv->mutex);
    audio_dispatch_wakeup();
}

static int audio_record_config(lisa_device_t *dev, const lisa_audio_record_config_t *config)
{
    lisa_audio_priv_t *priv = (lisa_audio_priv_t *)dev->priv_data;
    bool recovery_required = false;
    int ret = audio_dispatch_request_quiesce(priv, true, false);
    if (ret != LISA_DEVICE_OK) {
        return ret;
    }

    ret = arcs_audio_record_control(&priv->record,
                                    LISA_AUDIO_IOCTL_RECORD_STOP, NULL);
    recovery_required = ret != LISA_DEVICE_OK;
    if (ret == LISA_DEVICE_OK) {
        ret = audio_dispatch_wait_quiesced(priv);
        recovery_required = ret != LISA_DEVICE_OK;
    }
    if (ret == LISA_DEVICE_OK) {
        audio_drain_all_ready(priv);
        ret = arcs_audio_record_config(&priv->record, config);
    }
    if (recovery_required) {
        lisa_audio_request_recovery(&priv->record.recovery_pending,
                                    &priv->record.recovery_reasons,
                                    LISA_AUDIO_RECOVERY_CONTROL);
    }
    if (!recovery_required) {
        audio_dispatch_resume(priv);
    } else {
        audio_dispatch_resume_recovery(priv);
    }
    return ret;
}

static int audio_record_control(lisa_device_t *dev, uint32_t cmd, void *arg)
{
    lisa_audio_priv_t *priv = (lisa_audio_priv_t *)dev->priv_data;
    int ret;

    if (cmd == LISA_AUDIO_IOCTL_RECORD_STOP ||
        cmd == LISA_AUDIO_IOCTL_RECORD_RESET) {
        ret = audio_dispatch_request_quiesce(priv, true, false);
        if (ret != LISA_DEVICE_OK) {
            return ret;
        }

        ret = arcs_audio_record_control(&priv->record,
                                        LISA_AUDIO_IOCTL_RECORD_STOP, NULL);
        if (ret == LISA_DEVICE_OK) {
            ret = audio_dispatch_wait_quiesced(priv);
        }
        if (ret == LISA_DEVICE_OK) {
            audio_drain_all_ready(priv);
            if (priv->record.buffers != NULL) {
                ret = arcs_audio_record_rebuild_free_pool(&priv->record);
            }
        }
        if (ret == LISA_DEVICE_OK && cmd == LISA_AUDIO_IOCTL_RECORD_RESET) {
            ret = arcs_audio_record_control(&priv->record, cmd, arg);
        }
        if (ret != LISA_DEVICE_OK) {
            lisa_audio_request_recovery(&priv->record.recovery_pending,
                                        &priv->record.recovery_reasons,
                                        LISA_AUDIO_RECOVERY_CONTROL);
        }
        if (ret == LISA_DEVICE_OK) {
            audio_dispatch_resume(priv);
        } else {
            audio_dispatch_resume_recovery(priv);
        }

#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
        if (ret == LISA_DEVICE_OK) {
            if (cmd == LISA_AUDIO_IOCTL_RECORD_RESET) {
                priv->diag_run_epoch++;
                (void)lisa_audio_diag_marker(
                    LISA_AUDIO_DIAG_STREAM_RECORD, LISA_AUDIO_DIAG_MARK_RESET,
                    lisa_audio_timestamp_us(), priv->diag_run_epoch);
            } else {
                (void)lisa_audio_diag_marker(
                    LISA_AUDIO_DIAG_STREAM_RECORD,
                    LISA_AUDIO_DIAG_MARK_RECORD_STOP,
                    lisa_audio_timestamp_us(), priv->diag_run_epoch);
            }
        }
#endif
        return ret;
    }

    lisa_mutex_lock(priv->mutex, -1);
    if (priv->recovery_active || priv->dispatch_quiesce_requested) {
        lisa_mutex_unlock(priv->mutex);
        return LISA_DEVICE_ERR_BUSY;
    }
    if (cmd == LISA_AUDIO_IOCTL_RECORD_START &&
        priv->record.recovery_pending) {
        lisa_mutex_unlock(priv->mutex);
        return LISA_DEVICE_ERR_BUSY;
    }
    ret = arcs_audio_record_control(&priv->record, cmd, arg);

    /* Track record running state */
    if (ret == LISA_DEVICE_OK) {
        if (cmd == LISA_AUDIO_IOCTL_RECORD_START) {
            audio_drain_record_ready(priv);
            priv->record_running = true;
            priv->record_drop_samples = 0;
#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
            priv->diag_run_epoch++;
            (void)lisa_audio_diag_marker(
                LISA_AUDIO_DIAG_STREAM_RECORD,
                LISA_AUDIO_DIAG_MARK_RECORD_START,
                lisa_audio_timestamp_us(), priv->diag_run_epoch);
#endif
        }
    }
    lisa_mutex_unlock(priv->mutex);
    if (ret == LISA_DEVICE_OK) {
        audio_dispatch_wakeup();
    }
    if (priv->record.recovery_pending) {
        audio_dispatch_wakeup();
    }

    return ret;
}

static int audio_play_config(lisa_device_t *dev, const lisa_audio_play_config_t *config)
{
    lisa_audio_priv_t *priv = (lisa_audio_priv_t *)dev->priv_data;
    if (priv->play.state != PLAY_STATE_IDLE) {
        return LISA_DEVICE_ERR_INVALID;
    }
    bool recovery_required = false;
    int ret = audio_dispatch_request_quiesce(priv, false, true);
    if (ret != LISA_DEVICE_OK) {
        return ret;
    }

    ret = arcs_audio_play_control(&priv->play,
                                  LISA_AUDIO_IOCTL_PLAY_STOP, NULL);
    recovery_required = ret != LISA_DEVICE_OK;
    if (ret == LISA_DEVICE_OK) {
        ret = audio_dispatch_wait_quiesced(priv);
        recovery_required = ret != LISA_DEVICE_OK;
    }
    if (ret == LISA_DEVICE_OK) {
        ret = arcs_audio_play_control(&priv->play,
                                      LISA_AUDIO_IOCTL_PLAY_STOP, NULL);
        recovery_required = ret != LISA_DEVICE_OK;
    }
    if (ret == LISA_DEVICE_OK) {
        audio_drain_all_ready(priv);
        if (!arcs_audio_play_runtime_quiescent(&priv->play)) {
            ret = LISA_DEVICE_ERR_BUSY;
            recovery_required = true;
        } else {
            ret = arcs_audio_play_config(&priv->play, config);
        }
    }
    if (recovery_required) {
        lisa_audio_request_recovery(&priv->play.recovery_pending,
                                    &priv->play.recovery_reasons,
                                    LISA_AUDIO_RECOVERY_CONTROL);
    }
    if (!recovery_required) {
        audio_dispatch_resume(priv);
    } else {
        audio_dispatch_resume_recovery(priv);
    }
    return ret;
}

static int audio_play_write(lisa_device_t *dev, const void *buffer, uint32_t samples)
{
    lisa_audio_priv_t *priv = (lisa_audio_priv_t *)dev->priv_data;
    int ret = audio_play_api_enter(priv, buffer);
    if (ret != LISA_DEVICE_OK) {
        return ret;
    }

    ret = arcs_audio_play_write(&priv->play, buffer, samples);
    audio_play_api_exit(priv);
    if (priv->play.recovery_pending) {
        audio_dispatch_wakeup();
    }
    return ret;
}

static int audio_play_get_buffer(lisa_device_t *dev, void **buffer, uint32_t timeout_ms)
{
    lisa_audio_priv_t *priv = (lisa_audio_priv_t *)dev->priv_data;
    int ret = audio_play_api_enter(priv, NULL);
    if (ret != LISA_DEVICE_OK) {
        return ret;
    }

    ret = arcs_audio_play_get_buffer(&priv->play, buffer, timeout_ms);
    audio_play_api_exit(priv);
    if (priv->play.recovery_pending) {
        audio_dispatch_wakeup();
    }
    return ret;
}

static int audio_play_control(lisa_device_t *dev, uint32_t cmd, void *arg)
{
    lisa_audio_priv_t *priv = (lisa_audio_priv_t *)dev->priv_data;
    int ret;

    if (cmd == LISA_AUDIO_IOCTL_PLAY_STOP) {
        ret = audio_dispatch_request_quiesce(priv, false, true);
        if (ret != LISA_DEVICE_OK) {
            return ret;
        }

        ret = arcs_audio_play_control(&priv->play,
                                      LISA_AUDIO_IOCTL_PLAY_STOP, arg);
        if (ret == LISA_DEVICE_OK) {
            ret = audio_dispatch_wait_quiesced(priv);
        }
        if (ret == LISA_DEVICE_OK) {
            ret = arcs_audio_play_control(&priv->play,
                                          LISA_AUDIO_IOCTL_PLAY_STOP, arg);
        }
        if (ret == LISA_DEVICE_OK) {
            audio_drain_all_ready(priv);
            if (priv->play.play_buffers != NULL) {
                ret = arcs_audio_play_rebuild_free_pool(&priv->play);
            }
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
            if (ret == LISA_DEVICE_OK && priv->play.echo_fifo != NULL) {
                ret = arcs_audio_echo_rebuild_free_pool(&priv->play);
            }
#endif
        }
        if (ret != LISA_DEVICE_OK) {
            lisa_audio_request_recovery(&priv->play.recovery_pending,
                                        &priv->play.recovery_reasons,
                                        LISA_AUDIO_RECOVERY_CONTROL);
        }
        if (ret == LISA_DEVICE_OK) {
            audio_dispatch_resume(priv);
        } else {
            audio_dispatch_resume_recovery(priv);
        }
#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
        if (ret == LISA_DEVICE_OK) {
            (void)lisa_audio_diag_marker(
                LISA_AUDIO_DIAG_STREAM_ECHO,
                LISA_AUDIO_DIAG_MARK_PLAY_STOP,
                lisa_audio_timestamp_us(), priv->diag_run_epoch);
        }
#endif
        return ret;
    }

    lisa_mutex_lock(priv->mutex, -1);
    if (priv->recovery_active || priv->dispatch_quiesce_requested) {
        lisa_mutex_unlock(priv->mutex);
        return LISA_DEVICE_ERR_BUSY;
    }
    if (cmd == LISA_AUDIO_IOCTL_PLAY_START &&
        (priv->play.recovery_pending
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
         || priv->play.echo_recovery_pending
#endif
        )) {
        lisa_mutex_unlock(priv->mutex);
        return LISA_DEVICE_ERR_BUSY;
    }
    ret = arcs_audio_play_control(&priv->play, cmd, arg);

    /* Track play running state */
    if (ret == LISA_DEVICE_OK) {
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
        if (cmd == LISA_AUDIO_IOCTL_PLAY_START) {
            audio_drain_echo_ready(priv);
            priv->play_running = true;
            priv->echo_drop_samples = 0;
#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
            priv->diag_run_epoch++;
            (void)lisa_audio_diag_marker(
                LISA_AUDIO_DIAG_STREAM_ECHO,
                LISA_AUDIO_DIAG_MARK_PLAY_START,
                lisa_audio_timestamp_us(), priv->diag_run_epoch);
#endif
        }
#endif
    }
    lisa_mutex_unlock(priv->mutex);
    if (ret == LISA_DEVICE_OK) {
        audio_dispatch_wakeup();
    }
    if (priv->play.recovery_pending) {
        audio_dispatch_wakeup();
    }
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
    if (priv->play.echo_recovery_pending) {
        audio_dispatch_wakeup();
    }
#endif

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
            return arcs_audio_play_control(&priv->play, cmd, arg);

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

uint8_t audio_event_queue_depth_from_isr(audio_event_type_t type)
{
    QueueHandle_t queue = NULL;
    if (type == AUDIO_EVENT_TYPE_RECORD) {
        queue = audio_priv.record_queue;
    }
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
    else if (type == AUDIO_EVENT_TYPE_ECHO) {
        queue = audio_priv.echo_queue;
    }
#endif
    if (queue == NULL) {
        return 0;
    }
    UBaseType_t depth = uxQueueMessagesWaitingFromISR(queue);
    return depth > UINT8_MAX ? UINT8_MAX : (uint8_t)depth;
}

static inline void audio_dispatch_wakeup_from_isr(BaseType_t *yield)
{
    if (audio_priv.dispatch_task != NULL) {
        vTaskNotifyGiveFromISR(audio_priv.dispatch_task, yield);
    }
}

static inline void audio_dispatch_wakeup(void)
{
    if (audio_priv.dispatch_task != NULL) {
        xTaskNotifyGive(audio_priv.dispatch_task);
    }
}

void audio_dispatch_recovery_from_isr(BaseType_t *yield)
{
    audio_dispatch_wakeup_from_isr(yield);
}

#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
static lisa_audio_diag_token_t audio_diag_token_from_event(
    const internal_audio_event_t *event)
{
    return (lisa_audio_diag_token_t){
        .stream = event->type == AUDIO_EVENT_TYPE_RECORD
                      ? LISA_AUDIO_DIAG_STREAM_RECORD
                      : LISA_AUDIO_DIAG_STREAM_ECHO,
        .slot = event->diag_trace_slot,
        .sequence = event->diag_sequence,
    };
}

static uint8_t audio_diag_queue_depth_from_isr(QueueHandle_t queue)
{
    UBaseType_t depth = uxQueueMessagesWaitingFromISR(queue);
    return depth > UINT8_MAX ? UINT8_MAX : (uint8_t)depth;
}
#endif

#if defined(CONFIG_LISA_AUDIO_DIAGNOSTICS)
static void audio_diag_report(lisa_audio_priv_t *priv)
{
    static uint32_t last_diag_ms;
    uint32_t now_ms = SysTimeMsGet();
    uint32_t echo_xfer_query_fail = 0;
    uint32_t echo_short = 0;
    uint32_t echo_addr_mismatch = 0;
    uint32_t echo_reload_fail = 0;
    uint32_t echo_free_empty = 0;
    uint32_t echo_drop = 0;
    uint32_t echo_state = 0;
    uint32_t echo_rebuild_fail = 0;
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
    echo_xfer_query_fail = priv->play.echo_xfer_query_fail_count;
    echo_short = priv->play.echo_short_block_count;
    echo_addr_mismatch = priv->play.echo_buffer_address_mismatch_count;
    echo_reload_fail = priv->play.echo_reload_fail_count;
    echo_free_empty = priv->play.echo_free_pool_empty_count;
    echo_drop = priv->play.echo_current_frame_drop_count;
    echo_state = priv->play.echo_buffer_state_error_count;
    echo_rebuild_fail = priv->play.echo_pool_rebuild_failure_count;
#endif
    if ((uint32_t)(now_ms - last_diag_ms) < AUDIO_DIAG_PERIOD_MS) {
        return;
    }
    LOGI("audio diag: rec_full=%u echo_full=%u paired=%u gap>%lluus=%u max_gap=%lluus order_drop=%u phase_echo_drop=%u stale_echo_drop=%u order_resync>%lluus=%u max_order_gap=%lluus wait=%u qrec=%u qecho=%u rec_xfer_query_fail=%u rec_short=%u echo_xfer_query_fail=%u echo_short=%u echo_addr_mismatch=%u echo_reload_fail=%u rec_free_empty=%u rec_drop=%u rec_state=%u rec_ready_hwm=%u rec_rebuild_fail=%u rec_unknown=%u rec_fifo_full=%u rec_fifo_overrun=%u echo_free_empty=%u echo_drop=%u echo_state=%u echo_ready_hwm=%u echo_rebuild_fail=%u echo_unknown=%u play_fifo_empty=%u play_fifo_underrun=%u",
         priv->record_queue_full_count, priv->echo_queue_full_count,
         priv->paired_frame_count, AUDIO_TIMESTAMP_GAP_WARN_US,
         priv->timestamp_gap_count, priv->max_timestamp_gap_us,
         priv->timestamp_order_drop_count,
         priv->timestamp_phase_echo_drop_count,
         priv->timestamp_stale_echo_drop_count,
         AUDIO_TIMESTAMP_ORDER_RESYNC_US,
         priv->timestamp_order_resync_count,
         priv->max_timestamp_order_gap_us,
         priv->unpaired_wait_count,
         (unsigned int)uxQueueMessagesWaiting(priv->record_queue),
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
         (unsigned int)uxQueueMessagesWaiting(priv->echo_queue)
#else
         0U
#endif
         , priv->record.dma_xfer_query_fail_count,
         priv->record.dma_short_block_count,
         echo_xfer_query_fail,
         echo_short, echo_addr_mismatch, echo_reload_fail,
         priv->record.free_pool_empty_count,
         priv->record.current_frame_drop_count,
         priv->record.buffer_state_error_count,
         priv->record_ready_high_water,
         priv->record.pool_rebuild_failure_count,
         priv->record.dma_buffer_address_mismatch_count,
         priv->record.fifo_full_count,
         priv->record.fifo_overrun_count,
         echo_free_empty, echo_drop, echo_state,
         priv->echo_ready_high_water,
         echo_rebuild_fail, echo_addr_mismatch,
         priv->play.tx_fifo_empty_count,
         priv->play.tx_fifo_underrun_count
    );
    last_diag_ms = now_ms;
}
#endif

audio_event_submit_result_t audio_submit_event_from_isr(
    internal_audio_event_t *event)
{
    audio_event_submit_result_t result = AUDIO_EVENT_DROPPED;
    if (!event) return AUDIO_EVENT_DROPPED;

    BaseType_t yield = pdFALSE;
    /* Select target queue and skip counter based on event type */
    if (event->type == AUDIO_EVENT_TYPE_RECORD) {
        if (audio_priv.record_queue == NULL) {
            return AUDIO_EVENT_DROPPED;
        }
        
        if(audio_priv.phase_comp.record_skip_samples > audio_priv.record_drop_samples){
            audio_priv.record_drop_samples += event->samples;
#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
            lisa_audio_diag_drop(
                audio_diag_token_from_event(event),
                LISA_AUDIO_DIAG_EVENT_DROP_PHASE_CONFIG);
#endif
            return AUDIO_EVENT_DROPPED;
        }
            /* Send to target queue */
#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
        uint8_t queue_depth = audio_diag_queue_depth_from_isr(audio_priv.record_queue);
#endif
        BaseType_t send_result = xQueueSendFromISR(audio_priv.record_queue, event, &yield);
        if (send_result != pdPASS) {
            /* ISR only counts; dispatcher emits a rate-limited summary. */
#if defined(CONFIG_LISA_AUDIO_DIAGNOSTICS)
            audio_priv.record_queue_full_count++;
#endif
        } else {
            result = AUDIO_EVENT_RETAINED;
#if defined(CONFIG_LISA_AUDIO_DIAGNOSTICS)
            UBaseType_t ready_depth =
                uxQueueMessagesWaitingFromISR(audio_priv.record_queue);
            if (ready_depth > audio_priv.record_ready_high_water) {
                audio_priv.record_ready_high_water = ready_depth;
            }
#endif
            audio_dispatch_wakeup_from_isr(&yield);
        }
#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
        lisa_audio_diag_queue_result(
            audio_diag_token_from_event(event), queue_depth,
            send_result == pdPASS ? 0 : LISA_DEVICE_ERR_NO_MEM,
            send_result == pdPASS ? 0u : LISA_AUDIO_DIAG_FLAG_QUEUE_FULL);
#endif
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
    } else if (event->type == AUDIO_EVENT_TYPE_ECHO) {
        if (audio_priv.echo_queue == NULL) {
            return AUDIO_EVENT_DROPPED;
        }

        if(audio_priv.phase_comp.echo_skip_samples > audio_priv.echo_drop_samples){
            audio_priv.echo_drop_samples += event->samples;
#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
            lisa_audio_diag_drop(
                audio_diag_token_from_event(event),
                LISA_AUDIO_DIAG_EVENT_DROP_PHASE_CONFIG);
#endif
            return AUDIO_EVENT_DROPPED;
        }

        /* Send to target queue */
#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
        uint8_t queue_depth = audio_diag_queue_depth_from_isr(audio_priv.echo_queue);
#endif
        BaseType_t send_result = xQueueSendFromISR(audio_priv.echo_queue, event, &yield);
        if (send_result != pdPASS) {
            /* ISR only counts; dispatcher emits a rate-limited summary. */
#if defined(CONFIG_LISA_AUDIO_DIAGNOSTICS)
            audio_priv.echo_queue_full_count++;
#endif
        } else {
            result = AUDIO_EVENT_RETAINED;
#if defined(CONFIG_LISA_AUDIO_DIAGNOSTICS)
            UBaseType_t ready_depth =
                uxQueueMessagesWaitingFromISR(audio_priv.echo_queue);
            if (ready_depth > audio_priv.echo_ready_high_water) {
                audio_priv.echo_ready_high_water = ready_depth;
            }
#endif
            audio_dispatch_wakeup_from_isr(&yield);
        }
#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
        lisa_audio_diag_queue_result(
            audio_diag_token_from_event(event), queue_depth,
            send_result == pdPASS ? 0 : LISA_DEVICE_ERR_NO_MEM,
            send_result == pdPASS ? 0u : LISA_AUDIO_DIAG_FLAG_QUEUE_FULL);
#endif
#endif
    }

    portYIELD_FROM_ISR(yield);

    return result;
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
    priv->mutex = lisa_mutex_create();
    if (!priv->mutex) {
        return LISA_DEVICE_ERR_INIT_FAIL;
    }
    priv->dispatch_state = xEventGroupCreate();
    if (priv->dispatch_state == NULL) {
        lisa_mutex_delete(priv->mutex);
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
        if (priv->record_queue) vQueueDelete(priv->record_queue);
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
        if (priv->echo_queue) vQueueDelete(priv->echo_queue);
#endif
        vEventGroupDelete(priv->dispatch_state);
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
        vEventGroupDelete(priv->dispatch_state);
        lisa_mutex_delete(priv->mutex);
        return LISA_DEVICE_ERR_INIT_FAIL;
    }

    int ret = arcs_audio_record_init(&priv->record);
    if (ret != LISA_DEVICE_OK) {
        return ret;
    }

    ret = arcs_audio_play_init(&priv->play);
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
#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
    priv->diag_run_epoch++;
    (void)lisa_audio_diag_marker(LISA_AUDIO_DIAG_STREAM_RECORD,
                                 LISA_AUDIO_DIAG_MARK_RESET,
                                 lisa_audio_timestamp_us(),
                                 priv->diag_run_epoch);
#endif
#if defined(CONFIG_LISA_AUDIO_DIAGNOSTICS)
    priv->record_queue_full_count = 0;
    priv->echo_queue_full_count = 0;
    priv->paired_frame_count = 0;
    priv->timestamp_gap_count = 0;
    priv->max_timestamp_gap_us = 0;
    priv->timestamp_order_drop_count = 0;
    priv->timestamp_phase_echo_drop_count = 0;
    priv->timestamp_stale_echo_drop_count = 0;
    priv->timestamp_order_resync_count = 0;
    priv->max_timestamp_order_gap_us = 0;
    priv->unpaired_wait_count = 0;
#endif

    return LISA_DEVICE_OK;
}

static int audio_init(void)
{
    memset(&audio_priv, 0, sizeof(audio_priv));
#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
    lisa_audio_diag_init();
#endif

    int ret = arcs_audio_init_resources(&audio_priv);
    if (ret != LISA_DEVICE_OK) {
        return ret;
    }

    return arcs_audio_init_hw(&audio_priv);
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
 * - resume_restore：复用 arcs_audio_init_hw，把驱动层的运行/同步字段拉回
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
static int32_t arcs_audio_pm_check_idle(void *ctx)
{
    lisa_audio_priv_t *priv = (lisa_audio_priv_t *)ctx;
    if (priv == NULL) {
        return 0; /* 未知上下文时禁止睡眠，避免设备状态不明 */
    }
    if (priv->dispatch_quiesce_requested || priv->recovery_active) {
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

static int32_t arcs_audio_pm_prepare_suspend(void *ctx)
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

static int32_t arcs_audio_pm_resume_restore(void *ctx)
{
    lisa_audio_priv_t *priv = (lisa_audio_priv_t *)ctx;
    if (priv == NULL) {
        return -1;
    }
    return arcs_audio_init_hw(priv);
}

static const lisa_pm_system_ops_t arcs_audio_pm_ops = {
    .check_idle      = arcs_audio_pm_check_idle,
    .prepare_suspend = arcs_audio_pm_prepare_suspend,
    .resume_restore  = arcs_audio_pm_resume_restore,
};
#endif /* CONFIG_LISA_PM */

#if CONFIG_LISA_PM
#define ARCS_AUDIO0_PM_OPS_PTR (&arcs_audio_pm_ops)
#else
#define ARCS_AUDIO0_PM_OPS_PTR NULL
#endif

static bool audio_pair_wait_timed_out(lisa_audio_priv_t *priv,
                                      bool record_ready,
                                      bool echo_ready,
                                      bool pair_progress)
{
    lisa_audio_pair_wait_action_t action = lisa_audio_pair_wait_update(
        &priv->pair_wait_tracker, pair_progress, pair_progress,
        SysTimeMsGet(), AUDIO_PAIR_STALL_TIMEOUT_MS);
    if (action != LISA_AUDIO_PAIR_WAIT_RECOVER) {
        return false;
    }

    __atomic_fetch_or(&priv->recovery_reasons,
                      LISA_AUDIO_RECOVERY_PAIR_STALL,
                      __ATOMIC_RELAXED);
    lisa_audio_request_recovery(&priv->record.recovery_pending,
                                &priv->record.recovery_reasons,
                                LISA_AUDIO_RECOVERY_PAIR_STALL);
    lisa_audio_request_recovery(&priv->play.recovery_pending,
                                &priv->play.recovery_reasons,
                                LISA_AUDIO_RECOVERY_PAIR_STALL);
    LOGE("Audio pair stalled: timeout_ms=%u record_ready=%u echo_ready=%u rec_depth=%u echo_depth=%u",
         AUDIO_PAIR_STALL_TIMEOUT_MS,
         record_ready ? 1U : 0U, echo_ready ? 1U : 0U,
         (unsigned int)uxQueueMessagesWaiting(priv->record_queue),
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
         (unsigned int)uxQueueMessagesWaiting(priv->echo_queue)
#else
         0U
#endif
    );
    priv->pair_wait_tracker.waiting = false;
    return true;
}

static unsigned int audio_queue_depth(QueueHandle_t queue)
{
    return queue != NULL
               ? (unsigned int)uxQueueMessagesWaiting(queue)
               : 0U;
}

static void audio_log_recovery_reasons(uint32_t reasons)
{
#define AUDIO_LOG_RECOVERY_REASON(bit, name) \
    do {                                      \
        if ((reasons & (bit)) != 0U) {        \
            LOGE("Audio recovery trigger: %s", name); \
        }                                     \
    } while (0)

    AUDIO_LOG_RECOVERY_REASON(LISA_AUDIO_RECOVERY_RECORD_DUAL_DONE,
                              "record_dual_done");
    AUDIO_LOG_RECOVERY_REASON(LISA_AUDIO_RECOVERY_RECORD_XFER_QUERY,
                              "record_xfer_query_failure");
    AUDIO_LOG_RECOVERY_REASON(LISA_AUDIO_RECOVERY_RECORD_SHORT_BLOCK,
                              "record_short_block");
    AUDIO_LOG_RECOVERY_REASON(LISA_AUDIO_RECOVERY_RECORD_OWNERSHIP,
                              "record_ownership_failure");
    AUDIO_LOG_RECOVERY_REASON(LISA_AUDIO_RECOVERY_RECORD_RELOAD,
                              "record_reload_failure");
    AUDIO_LOG_RECOVERY_REASON(LISA_AUDIO_RECOVERY_PLAY_DUAL_DONE,
                              "play_dual_done");
    AUDIO_LOG_RECOVERY_REASON(LISA_AUDIO_RECOVERY_PLAY_OWNERSHIP,
                              "play_ownership_failure");
    AUDIO_LOG_RECOVERY_REASON(LISA_AUDIO_RECOVERY_PLAY_RELOAD,
                              "play_reload_failure");
    AUDIO_LOG_RECOVERY_REASON(LISA_AUDIO_RECOVERY_ECHO_DUAL_DONE,
                              "echo_dual_done");
    AUDIO_LOG_RECOVERY_REASON(LISA_AUDIO_RECOVERY_ECHO_XFER_QUERY,
                              "echo_xfer_query_failure");
    AUDIO_LOG_RECOVERY_REASON(LISA_AUDIO_RECOVERY_ECHO_SHORT_BLOCK,
                              "echo_short_block");
    AUDIO_LOG_RECOVERY_REASON(LISA_AUDIO_RECOVERY_ECHO_OWNERSHIP,
                              "echo_ownership_failure");
    AUDIO_LOG_RECOVERY_REASON(LISA_AUDIO_RECOVERY_ECHO_RELOAD,
                              "echo_reload_failure");
    AUDIO_LOG_RECOVERY_REASON(LISA_AUDIO_RECOVERY_POOL_REBUILD,
                              "pool_rebuild_failure");
    AUDIO_LOG_RECOVERY_REASON(LISA_AUDIO_RECOVERY_CONTROL,
                              "control_or_restart_failure");
    AUDIO_LOG_RECOVERY_REASON(LISA_AUDIO_RECOVERY_UNKNOWN,
                              "unknown_legacy_trigger");
    AUDIO_LOG_RECOVERY_REASON(LISA_AUDIO_RECOVERY_PAIR_STALL,
                              "pair_stall_timeout");

#undef AUDIO_LOG_RECOVERY_REASON
}

static void audio_log_ownership_diag(const char *stream,
                                     lisa_audio_ownership_diag_t *diag)
{
    uint32_t site = lisa_audio_ownership_diag_site(diag);
    if (site == LISA_AUDIO_OWNERSHIP_NONE ||
        site == LISA_AUDIO_OWNERSHIP_SITE_CAPTURING) {
        return;
    }

    LOGE("Audio ownership detail: stream=%s site=%s event=0x%08x completed=%p completed_state=%s replacement=%p replacement_state=%s ready=%u free=%u",
         stream, lisa_audio_ownership_site_name(site),
         (unsigned int)diag->dma_event, (void *)diag->completed_addr,
         lisa_audio_buffer_state_name(diag->completed_state),
         (void *)diag->replacement_addr,
         lisa_audio_buffer_state_name(diag->replacement_state),
         (unsigned int)diag->ready_depth,
         (unsigned int)diag->free_depth);
    lisa_audio_ownership_diag_clear(diag);
}

static void audio_handle_pending_recovery(lisa_audio_priv_t *priv)
{
    bool record_pending = __atomic_load_n(&priv->record.recovery_pending,
                                          __ATOMIC_ACQUIRE);
    bool play_pending = __atomic_load_n(&priv->play.recovery_pending,
                                        __ATOMIC_ACQUIRE);
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
    bool echo_pending = __atomic_load_n(&priv->play.echo_recovery_pending,
                                        __ATOMIC_ACQUIRE);
#else
    bool echo_pending = false;
#endif
    if (!record_pending && !play_pending && !echo_pending &&
        !priv->recovery_active) {
        return;
    }

    lisa_mutex_lock(priv->mutex, -1);
    if (priv->dispatch_quiesce_requested) {
        lisa_mutex_unlock(priv->mutex);
        return;
    }
    if (!priv->recovery_active) {
        priv->recovery_active = true;
        priv->recovery_record_restart_required = priv->record_running;
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
        priv->recovery_play_restart_required = priv->play_running;
#else
        priv->recovery_play_restart_required = false;
#endif
        priv->recovery_retry_count = 0;

        uint32_t reasons =
            __atomic_load_n(&priv->record.recovery_reasons,
                            __ATOMIC_ACQUIRE) |
            __atomic_load_n(&priv->play.recovery_reasons,
                            __ATOMIC_ACQUIRE);
        if (reasons == 0 && priv->recovery_reasons == 0) {
            reasons = LISA_AUDIO_RECOVERY_UNKNOWN;
        }
        __atomic_fetch_or(&priv->recovery_reasons, reasons,
                          __ATOMIC_RELAXED);
        LOGE("Audio recovery started: reasons=0x%08x record_running=%u play_running=%u rec_ready=%u echo_ready=%u rec_free=%u play_ready=%u play_free=%u echo_free=%u",
             (unsigned int)priv->recovery_reasons,
             priv->recovery_record_restart_required ? 1U : 0U,
             priv->recovery_play_restart_required ? 1U : 0U,
             audio_queue_depth(priv->record_queue),
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
             audio_queue_depth(priv->echo_queue),
#else
             0U,
#endif
             audio_queue_depth(priv->record.record_free_queue),
             audio_queue_depth(priv->play.play_queue),
             audio_queue_depth(priv->play.free_queue),
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
             audio_queue_depth(priv->play.echo_free_queue)
#else
             0U
#endif
        );
        audio_log_recovery_reasons(priv->recovery_reasons);
        audio_log_ownership_diag("record", &priv->record.ownership_diag);
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
        audio_log_ownership_diag("echo", &priv->play.echo_ownership_diag);
#endif
    }

    priv->recovery_retry_count++;
    priv->dispatch_quiesce_requested = true;
    priv->record_running = false;
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
    priv->play_running = false;
#endif
    priv->play_api_blocked = true;
    priv->play.producer_blocked = true;
    xEventGroupClearBits(priv->dispatch_state, AUDIO_PLAY_API_IDLE_BIT);
    if (priv->play_api_active_calls == 0) {
        xEventGroupSetBits(priv->dispatch_state, AUDIO_PLAY_API_IDLE_BIT);
    }
    lisa_mutex_unlock(priv->mutex);

    int record_stop_ret = arcs_audio_record_control(
        &priv->record, LISA_AUDIO_IOCTL_RECORD_STOP, NULL);
    int play_stop_ret = arcs_audio_play_control(
        &priv->play, LISA_AUDIO_IOCTL_PLAY_STOP, NULL);
    int play_api_ret = audio_play_api_wait_idle(priv);
    int play_second_stop_ret = LISA_DEVICE_OK;
    if (play_stop_ret == LISA_DEVICE_OK &&
        play_api_ret == LISA_DEVICE_OK) {
        play_second_stop_ret = arcs_audio_play_control(
            &priv->play, LISA_AUDIO_IOCTL_PLAY_STOP, NULL);
    }
    int record_ret = record_stop_ret;
    int play_ret = play_stop_ret != LISA_DEVICE_OK
                       ? play_stop_ret
                       : (play_api_ret != LISA_DEVICE_OK
                              ? play_api_ret
                              : play_second_stop_ret);
    int record_rebuild_ret = LISA_DEVICE_OK;
    int play_rebuild_ret = LISA_DEVICE_OK;
    int echo_rebuild_ret = LISA_DEVICE_OK;

    if (record_ret == LISA_DEVICE_OK) {
        audio_drain_record_ready(priv);
    }
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
    if (play_ret == LISA_DEVICE_OK) {
        audio_drain_echo_ready(priv);
    }
#endif

    if (record_ret == LISA_DEVICE_OK && priv->record.buffers != NULL) {
        record_rebuild_ret =
            arcs_audio_record_rebuild_free_pool(&priv->record);
        record_ret = record_rebuild_ret;
    }
    if (play_ret == LISA_DEVICE_OK && priv->play.play_buffers != NULL) {
        play_rebuild_ret = arcs_audio_play_rebuild_free_pool(&priv->play);
        play_ret = play_rebuild_ret;
    }
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
    if (play_ret == LISA_DEVICE_OK && priv->play.echo_fifo != NULL) {
        echo_rebuild_ret = arcs_audio_echo_rebuild_free_pool(&priv->play);
        play_ret = echo_rebuild_ret;
    }
#endif

    int record_start_ret = LISA_DEVICE_OK;
    int play_start_ret = LISA_DEVICE_OK;
    int record_cleanup_ret = LISA_DEVICE_OK;
    int play_cleanup_ret = LISA_DEVICE_OK;
    bool record_started = false;
    bool play_started = false;

    if (record_ret == LISA_DEVICE_OK && play_ret == LISA_DEVICE_OK) {
        __atomic_store_n(&priv->record.recovery_pending, false,
                         __ATOMIC_RELEASE);
        __atomic_store_n(&priv->play.recovery_pending, false,
                         __ATOMIC_RELEASE);
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
        __atomic_store_n(&priv->play.echo_recovery_pending, false,
                         __ATOMIC_RELEASE);
#endif
        __atomic_store_n(&priv->record.recovery_reasons, 0,
                         __ATOMIC_RELEASE);
        __atomic_store_n(&priv->play.recovery_reasons, 0,
                         __ATOMIC_RELEASE);

        if (priv->recovery_record_restart_required) {
            record_start_ret = arcs_audio_record_control(
                &priv->record, LISA_AUDIO_IOCTL_RECORD_START, NULL);
            record_started = record_start_ret == LISA_DEVICE_OK;
        }
        if (priv->recovery_play_restart_required) {
            play_start_ret = arcs_audio_play_control(
                &priv->play, LISA_AUDIO_IOCTL_PLAY_START, NULL);
            play_started = play_start_ret == LISA_DEVICE_OK;
        }
    }

    bool restart_failed = record_start_ret != LISA_DEVICE_OK ||
                          play_start_ret != LISA_DEVICE_OK ||
                          __atomic_load_n(&priv->record.recovery_pending,
                                          __ATOMIC_ACQUIRE) ||
                          __atomic_load_n(&priv->play.recovery_pending,
                                          __ATOMIC_ACQUIRE)
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
                          || __atomic_load_n(
                                 &priv->play.echo_recovery_pending,
                                 __ATOMIC_ACQUIRE)
#endif
        ;
    bool recovery_succeeded = record_ret == LISA_DEVICE_OK &&
                              play_ret == LISA_DEVICE_OK && !restart_failed;

    if (!recovery_succeeded) {
        if (record_started) {
            record_cleanup_ret = arcs_audio_record_control(
                &priv->record, LISA_AUDIO_IOCTL_RECORD_STOP, NULL);
        }
        if (play_started) {
            play_cleanup_ret = arcs_audio_play_control(
                &priv->play, LISA_AUDIO_IOCTL_PLAY_STOP, NULL);
        }

        uint32_t new_reasons =
            __atomic_load_n(&priv->record.recovery_reasons,
                            __ATOMIC_ACQUIRE) |
            __atomic_load_n(&priv->play.recovery_reasons,
                            __ATOMIC_ACQUIRE);
        if (new_reasons == 0) {
            new_reasons = LISA_AUDIO_RECOVERY_CONTROL;
        }
        if (record_rebuild_ret != LISA_DEVICE_OK ||
            play_rebuild_ret != LISA_DEVICE_OK ||
            echo_rebuild_ret != LISA_DEVICE_OK) {
            new_reasons |= LISA_AUDIO_RECOVERY_POOL_REBUILD;
        }
        __atomic_fetch_or(&priv->recovery_reasons, new_reasons,
                          __ATOMIC_RELAXED);
        if (priv->recovery_retry_count == 1U ||
            (priv->recovery_retry_count % 100U) == 0U) {
            LOGE("Audio recovery failed: retry=%u reasons=0x%08x stop(record=%d play=%d api=%d play2=%d) rebuild(record=%d play=%d echo=%d) start(record=%d play=%d) cleanup(record=%d play=%d)",
                 (unsigned int)priv->recovery_retry_count,
                 (unsigned int)priv->recovery_reasons,
                 record_stop_ret, play_stop_ret, play_api_ret,
                 play_second_stop_ret, record_rebuild_ret,
                 play_rebuild_ret, echo_rebuild_ret,
                 record_start_ret, play_start_ret,
                 record_cleanup_ret, play_cleanup_ret);
            audio_log_recovery_reasons(new_reasons);
            audio_log_ownership_diag("record", &priv->record.ownership_diag);
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
            audio_log_ownership_diag("echo", &priv->play.echo_ownership_diag);
#endif
        }

        bool borrowed = play_ret == LISA_DEVICE_ERR_BUSY &&
                        arcs_audio_play_has_outstanding_borrow(&priv->play);
        audio_dispatch_resume_recovery(priv);
        vTaskDelay(pdMS_TO_TICKS(AUDIO_RECOVERY_RETRY_DELAY_MS));
        if (borrowed) {
            audio_dispatch_wakeup();
        }
        return;
    }

    priv->record_running = priv->recovery_record_restart_required;
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
    priv->play_running = priv->recovery_play_restart_required;
#endif
    priv->record_drop_samples = 0;
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
    priv->echo_drop_samples = 0;
#endif
    priv->pair_wait_tracker.waiting = false;
    audio_log_ownership_diag("record", &priv->record.ownership_diag);
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
    audio_log_ownership_diag("echo", &priv->play.echo_ownership_diag);
#endif
    LOGI("Audio recovery completed: retries=%u reasons=0x%08x record_running=%u play_running=%u",
         (unsigned int)priv->recovery_retry_count,
         (unsigned int)priv->recovery_reasons,
         priv->recovery_record_restart_required ? 1U : 0U,
         priv->recovery_play_restart_required ? 1U : 0U);
    __atomic_store_n(&priv->recovery_reasons, 0, __ATOMIC_RELEASE);
    priv->recovery_record_restart_required = false;
    priv->recovery_play_restart_required = false;
    priv->recovery_retry_count = 0;
    audio_dispatch_resume(priv);
}

static void audio_dispatch_thread(void *arg)
{
    lisa_audio_priv_t *priv = (lisa_audio_priv_t *)arg;

    while (1) {
        if (priv->dispatch_quiesce_requested) {
            xEventGroupSetBits(priv->dispatch_state,
                               AUDIO_DISPATCH_QUIESCED_BIT);
            while (priv->dispatch_quiesce_requested) {
                ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            }
            continue;
        }

        audio_handle_pending_recovery(priv);

        internal_audio_event_t rec_evt = {0}, echo_evt = {0};
        bool record_reading = false;
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
        bool echo_reading = false;
#endif

        if (priv->record_running
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
            || priv->play_running
#endif
        ) {

#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
            if (priv->play_running && !priv->record_running) {
                priv->pair_wait_tracker.waiting = false;
                if (xQueueReceive(priv->echo_queue, &echo_evt,
                                  pdMS_TO_TICKS(WAIT_DATA_TIMEOUT)) != pdPASS) {
#if defined(CONFIG_LISA_AUDIO_DIAGNOSTICS)
                    audio_diag_report(priv);
#endif
                    continue;
                }

                echo_reading = arcs_audio_echo_mark_reading(
                    &priv->play, echo_evt.buffer);
                if (!echo_reading) {
                    continue;
                }

                lisa_audio_event_t out_event = {
                    .record_buffer = NULL,
                    .record_samples = 0,
                    .echo_buffer = echo_evt.buffer,
                    .echo_samples = echo_evt.samples,
                };
                for (int i = 0; i < priv->observer_count; i++) {
                    priv->observers[i].callback(&out_event,
                                                priv->observers[i].user_data);
                }
                (void)arcs_audio_echo_release_buffer(&priv->play,
                                                     echo_evt.buffer);
                continue;
            }

            if (priv->play_running) {
                /* 先确认两侧都有帧，再按回采、录音顺序消费，避免一侧先出队后错配。 */
                bool record_ready =
                    uxQueueMessagesWaiting(priv->record_queue) != 0;
                bool echo_ready =
                    uxQueueMessagesWaiting(priv->echo_queue) != 0;
                if (!priv->record_running || !echo_ready || !record_ready) {
#if defined(CONFIG_LISA_AUDIO_DIAGNOSTICS)
                    priv->unpaired_wait_count++;
                    audio_diag_report(priv);
#endif
                    if (priv->record_running &&
                        audio_pair_wait_timed_out(priv, record_ready,
                                                  echo_ready, false)) {
                        continue;
                    }
                    ulTaskNotifyTake(
                        pdFALSE,
                        priv->record_running
                            ? pdMS_TO_TICKS(AUDIO_PAIR_STALL_POLL_MS)
                            : portMAX_DELAY);
                    continue;
                }
                internal_audio_event_t rec_head = {0}, echo_head = {0};
                if (xQueuePeek(priv->echo_queue, &echo_head, 0) != pdPASS ||
                    xQueuePeek(priv->record_queue, &rec_head, 0) != pdPASS) {
#if defined(CONFIG_LISA_AUDIO_DIAGNOSTICS)
                    priv->unpaired_wait_count++;
                    audio_diag_report(priv);
#endif
                    record_ready =
                        uxQueueMessagesWaiting(priv->record_queue) != 0;
                    echo_ready =
                        uxQueueMessagesWaiting(priv->echo_queue) != 0;
                    if (audio_pair_wait_timed_out(priv, record_ready,
                                                  echo_ready, false)) {
                        continue;
                    }
                    ulTaskNotifyTake(
                        pdFALSE, pdMS_TO_TICKS(AUDIO_PAIR_STALL_POLL_MS));
                    continue;
                }
                /* Advancing echo by one generation makes its DMA completion
                 * timestamp fall in [record, record + one frame). */
                lisa_audio_pair_action_t pair_action =
                    lisa_audio_pair_action_for_mode(
#if defined(CONFIG_LISA_AUDIO_RECORD_ECHO_TIMESTAMP_SYNC)
                        true,
#else
                        false,
#endif
                        rec_head.timestamp, echo_head.timestamp,
                        AUDIO_RECORD_ECHO_FIXED_WINDOW_US);
                if (pair_action == LISA_AUDIO_PAIR_DROP_RECORD) {
#if defined(CONFIG_LISA_AUDIO_DIAGNOSTICS)
                    uint64_t order_gap_us = (echo_head.timestamp > rec_head.timestamp)
                                                ? (echo_head.timestamp - rec_head.timestamp)
                                                : (rec_head.timestamp - echo_head.timestamp);
                    if (order_gap_us > priv->max_timestamp_order_gap_us) {
                        priv->max_timestamp_order_gap_us = order_gap_us;
                    }
                    if (order_gap_us >= AUDIO_TIMESTAMP_ORDER_RESYNC_US) {
                        priv->timestamp_order_resync_count++;
                    }
#endif
                    if (xQueueReceive(priv->record_queue, &rec_evt, 0) == pdPASS) {
#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
                        lisa_audio_diag_drop(
                            audio_diag_token_from_event(&rec_evt),
                            LISA_AUDIO_DIAG_EVENT_DROP_RECORD);
#endif
#if defined(CONFIG_LISA_AUDIO_DIAGNOSTICS)
                        priv->timestamp_order_drop_count++;
#endif
                        if (arcs_audio_record_mark_reading(
                                &priv->record, rec_evt.buffer)) {
                            (void)arcs_audio_record_release_buffer(
                                &priv->record, rec_evt.buffer);
                        }
                    }
                    if (audio_pair_wait_timed_out(
                            priv,
                            uxQueueMessagesWaiting(priv->record_queue) != 0,
                            uxQueueMessagesWaiting(priv->echo_queue) != 0,
                            false)) {
                        continue;
                    }
#if defined(CONFIG_LISA_AUDIO_DIAGNOSTICS)
                    audio_diag_report(priv);
#endif
                    continue;
                }
                if (pair_action == LISA_AUDIO_PAIR_DROP_ECHO) {
#if defined(CONFIG_LISA_AUDIO_DIAGNOSTICS)
                    uint64_t order_gap_us = rec_head.timestamp - echo_head.timestamp;
                    bool stale_echo = order_gap_us >= AUDIO_TIMESTAMP_ORDER_RESYNC_US;
                    if (order_gap_us > priv->max_timestamp_order_gap_us) {
                        priv->max_timestamp_order_gap_us = order_gap_us;
                    }
#endif
                    if (xQueueReceive(priv->echo_queue, &echo_evt, 0) == pdPASS) {
#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
                        uint32_t drop_event =
                            (rec_head.timestamp - echo_head.timestamp) >=
                                    AUDIO_TIMESTAMP_ORDER_RESYNC_US
                                ? LISA_AUDIO_DIAG_EVENT_DROP_ECHO_STALE
                                : LISA_AUDIO_DIAG_EVENT_DROP_ECHO_PHASE;
                        lisa_audio_diag_drop(
                            audio_diag_token_from_event(&echo_evt), drop_event);
#endif
#if defined(CONFIG_LISA_AUDIO_DIAGNOSTICS)
                        if (stale_echo) {
                            priv->timestamp_stale_echo_drop_count++;
                            priv->timestamp_order_resync_count++;
                        } else {
                            priv->timestamp_phase_echo_drop_count++;
                        }
#endif
                        if (arcs_audio_echo_mark_reading(
                                &priv->play, echo_evt.buffer)) {
                            (void)arcs_audio_echo_release_buffer(
                                &priv->play, echo_evt.buffer);
                        }
                    }
                    if (audio_pair_wait_timed_out(
                            priv,
                            uxQueueMessagesWaiting(priv->record_queue) != 0,
                            uxQueueMessagesWaiting(priv->echo_queue) != 0,
                            false)) {
                        continue;
                    }
#if defined(CONFIG_LISA_AUDIO_DIAGNOSTICS)
                    audio_diag_report(priv);
#endif
                    continue;
                }
                /* Both queues were peeked above; consume without waiting so a
                 * receive failure cannot block after consuming only one side. */
                BaseType_t echo_received =
                    xQueueReceive(priv->echo_queue, &echo_evt, 0);
                BaseType_t record_received =
                    xQueueReceive(priv->record_queue, &rec_evt, 0);
                if (echo_received != pdPASS || record_received != pdPASS) {
                    if (echo_received == pdPASS &&
                        arcs_audio_echo_mark_reading(&priv->play,
                                                     echo_evt.buffer)) {
                        (void)arcs_audio_echo_release_buffer(&priv->play,
                                                             echo_evt.buffer);
                    }
                    if (record_received == pdPASS &&
                        arcs_audio_record_mark_reading(&priv->record,
                                                       rec_evt.buffer)) {
                        (void)arcs_audio_record_release_buffer(&priv->record,
                                                               rec_evt.buffer);
                    }
#if defined(CONFIG_LISA_AUDIO_DIAGNOSTICS)
                    priv->unpaired_wait_count++;
                    audio_diag_report(priv);
#endif
                    record_ready =
                        uxQueueMessagesWaiting(priv->record_queue) != 0;
                    echo_ready =
                        uxQueueMessagesWaiting(priv->echo_queue) != 0;
                    if (audio_pair_wait_timed_out(priv, record_ready,
                                                  echo_ready, false)) {
                        continue;
                    }
                    ulTaskNotifyTake(
                        pdFALSE, pdMS_TO_TICKS(AUDIO_PAIR_STALL_POLL_MS));
                    continue;
                }
                echo_reading = arcs_audio_echo_mark_reading(
                    &priv->play, echo_evt.buffer);
                record_reading = arcs_audio_record_mark_reading(
                    &priv->record, rec_evt.buffer);
                if (!echo_reading || !record_reading) {
                    if (echo_reading) {
                        (void)arcs_audio_echo_release_buffer(
                            &priv->play, echo_evt.buffer);
                    }
                    if (record_reading) {
                        (void)arcs_audio_record_release_buffer(
                            &priv->record, rec_evt.buffer);
                    }
                    continue;
                }
                (void)lisa_audio_pair_wait_update(
                    &priv->pair_wait_tracker, true, true,
                    SysTimeMsGet(), AUDIO_PAIR_STALL_TIMEOUT_MS);
#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
                lisa_audio_diag_pairing(
                    audio_diag_token_from_event(&rec_evt),
                    audio_diag_token_from_event(&echo_evt));
#endif
#if defined(CONFIG_LISA_AUDIO_DIAGNOSTICS)
                priv->paired_frame_count++;
                uint64_t gap_us = lisa_audio_timestamp_distance_us(
                    rec_evt.timestamp, echo_evt.timestamp);
                if (gap_us > AUDIO_TIMESTAMP_GAP_WARN_US) {
                    priv->timestamp_gap_count++;
                    if (gap_us > priv->max_timestamp_gap_us) {
                        priv->max_timestamp_gap_us = gap_us;
                    }
                }
#endif
            }
#endif

            if (priv->record_running
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
                && !priv->play_running
#endif
            ) {
                priv->pair_wait_tracker.waiting = false;
                if (xQueueReceive(priv->record_queue, &rec_evt, pdMS_TO_TICKS(WAIT_DATA_TIMEOUT)) != pdPASS) {
#if defined(CONFIG_LISA_AUDIO_DIAGNOSTICS)
                    audio_diag_report(priv);
#endif
                    continue;
                }
                record_reading = arcs_audio_record_mark_reading(
                    &priv->record, rec_evt.buffer);
                if (!record_reading) {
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

#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
            if (echo_reading) {
                (void)arcs_audio_echo_release_buffer(&priv->play,
                                                     echo_evt.buffer);
            }
#endif
            if (record_reading) {
                (void)arcs_audio_record_release_buffer(&priv->record,
                                                       rec_evt.buffer);
            }

#if defined(CONFIG_LISA_AUDIO_DIAGNOSTICS)
            audio_diag_report(priv);
#endif
        }
        /*waiting for running*/
        else {
            priv->pair_wait_tracker.waiting = false;
            ulTaskNotifyTake(pdFALSE, portMAX_DELAY);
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
                        ARCS_AUDIO0_PM_OPS_PTR,
                        NULL);
