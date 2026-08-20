/*
 * Copyright (c) 2025, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "lisa_audio.h"
#include "lisa_mutex.h"
#include "FreeRTOS.h"
#include "task.h"
#include "queue.h"
#include "event_groups.h"
#include "core_feature_base.h"
#include "ClockManager.h"
#include "lisa_audio_buffer_owner.h"
#include "lisa_audio_ownership_diag.h"

typedef enum {
    LISA_AUDIO_RECOVERY_RECORD_DUAL_DONE       = (1U << 0),
    LISA_AUDIO_RECOVERY_RECORD_XFER_QUERY      = (1U << 1),
    LISA_AUDIO_RECOVERY_RECORD_SHORT_BLOCK     = (1U << 2),
    LISA_AUDIO_RECOVERY_RECORD_OWNERSHIP       = (1U << 3),
    LISA_AUDIO_RECOVERY_RECORD_RELOAD          = (1U << 4),
    LISA_AUDIO_RECOVERY_PLAY_DUAL_DONE         = (1U << 5),
    LISA_AUDIO_RECOVERY_PLAY_OWNERSHIP         = (1U << 6),
    LISA_AUDIO_RECOVERY_PLAY_RELOAD            = (1U << 7),
    LISA_AUDIO_RECOVERY_ECHO_DUAL_DONE         = (1U << 8),
    LISA_AUDIO_RECOVERY_ECHO_XFER_QUERY        = (1U << 9),
    LISA_AUDIO_RECOVERY_ECHO_SHORT_BLOCK       = (1U << 10),
    LISA_AUDIO_RECOVERY_ECHO_OWNERSHIP         = (1U << 11),
    LISA_AUDIO_RECOVERY_ECHO_RELOAD            = (1U << 12),
    LISA_AUDIO_RECOVERY_POOL_REBUILD           = (1U << 13),
    LISA_AUDIO_RECOVERY_CONTROL                = (1U << 14),
    LISA_AUDIO_RECOVERY_UNKNOWN                = (1U << 15),
    LISA_AUDIO_RECOVERY_PAIR_STALL             = (1U << 16),
} lisa_audio_recovery_reason_t;

static inline void lisa_audio_request_recovery(
    volatile bool *pending, volatile uint32_t *reasons, uint32_t reason)
{
    __atomic_fetch_or(reasons, reason, __ATOMIC_RELAXED);
    __atomic_store_n(pending, true, __ATOMIC_RELEASE);
}

#if defined(CONFIG_LISA_AUDIO_DIAGNOSTICS)
#define RECORD_DIAG_FREE_EMPTY(priv) ((priv)->free_pool_empty_count++)
#define RECORD_DIAG_DROP(priv) ((priv)->current_frame_drop_count++)
#define RECORD_DIAG_STATE_ERROR(priv) ((priv)->buffer_state_error_count++)
#define RECORD_DIAG_REBUILD_FAILURE(priv) ((priv)->pool_rebuild_failure_count++)
#define PLAY_DIAG_ECHO_FREE_EMPTY(priv) ((priv)->echo_free_pool_empty_count++)
#define PLAY_DIAG_ECHO_DROP(priv) ((priv)->echo_current_frame_drop_count++)
#define PLAY_DIAG_ECHO_STATE_ERROR(priv) ((priv)->echo_buffer_state_error_count++)
#define PLAY_DIAG_ECHO_REBUILD_FAILURE(priv) \
    ((priv)->echo_pool_rebuild_failure_count++)
#else
#define RECORD_DIAG_FREE_EMPTY(priv) ((void)0)
#define RECORD_DIAG_DROP(priv) ((void)0)
#define RECORD_DIAG_STATE_ERROR(priv) ((void)0)
#define RECORD_DIAG_REBUILD_FAILURE(priv) ((void)0)
#define PLAY_DIAG_ECHO_FREE_EMPTY(priv) ((void)0)
#define PLAY_DIAG_ECHO_DROP(priv) ((void)0)
#define PLAY_DIAG_ECHO_STATE_ERROR(priv) ((void)0)
#define PLAY_DIAG_ECHO_REBUILD_FAILURE(priv) ((void)0)
#endif

static inline uint64_t lisa_audio_timestamp_us(void)
{
    uint32_t freq = CRM_GetMtimeFreq();
    return freq ? ((__get_rv_time() * 1000000ULL) / freq) : 0;
}

/* ===== Internal Dispatcher Structures ===== */
typedef enum {
    AUDIO_EVENT_TYPE_RECORD,
    AUDIO_EVENT_TYPE_ECHO,
} audio_event_type_t;

typedef enum {
    AUDIO_EVENT_RETAINED = 0,
    AUDIO_EVENT_DROPPED,
} audio_event_submit_result_t;

// Event from ISR to dispatcher
typedef struct {
    audio_event_type_t type;
    void *buffer;
    uint32_t samples;
    uint64_t timestamp;
#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
    uint32_t diag_sequence;
    uint16_t diag_trace_slot;
#endif
} internal_audio_event_t;


/* ===== Record Internal Structures ===== */

typedef struct {
    lisa_mutex_t *mutex;

    void *hdrv;                           /* ADC_PDM 驱动句柄 */
    lisa_audio_record_config_t config;
    lisa_audio_status_t status;

    /* 缓冲区管理 */
    void *queue;                          /* x_queue_t */
    void **buffers;                       /* 缓冲区指针数组 */
    QueueHandle_t record_free_queue;
    uint8_t *buffer_states;
    lisa_audio_buffer_owner_t buffer_owner;
    uint8_t buffer_count;
    uint16_t buffer_samples;
    uint32_t buffer_size;
    uint8_t allocated_buffer_count;
    uint32_t allocated_buffer_size;
    void *record_dma_buffer;

    bool is_running;
    bool initialized;
    bool adc_initialized;
    volatile bool recovery_pending;
    volatile uint32_t recovery_reasons;
    lisa_audio_ownership_diag_t ownership_diag;
#if defined(CONFIG_LISA_AUDIO_DIAGNOSTICS)
    volatile uint32_t free_pool_empty_count;
    volatile uint32_t current_frame_drop_count;
    volatile uint32_t buffer_state_error_count;
    volatile uint32_t dma_xfer_query_fail_count;
    volatile uint32_t dma_short_block_count;
    volatile uint32_t dma_buffer_address_mismatch_count;
    volatile uint32_t pool_rebuild_failure_count;
    volatile uint32_t fifo_full_count;
    volatile uint32_t fifo_overrun_count;
#endif
} lisa_audio_record_priv_t;

/* ===== Play Internal Structures ===== */

typedef struct {
    void *addr;
    uint32_t size;
} play_item_t;

typedef enum {
    PLAY_STATE_IDLE = 0,
    PLAY_STATE_PLAY_REQ,
    PLAY_STATE_PLAY_RUN,
    PLAY_STATE_STOP_REQ
} play_state_t;

typedef struct {
    lisa_mutex_t *mutex;

    void *hdrv;                           /* DAC 驱动句柄 */
    lisa_audio_play_config_t config;
    lisa_audio_status_t status;

    /* Ping-Pong 缓冲 */
    void *ping_addr;
    void *pong_addr;

    /* 缓冲池 */
    QueueHandle_t play_queue;
    QueueHandle_t free_queue;
    uint8_t *buffer_pool;
    void **play_buffers;
    uint8_t *play_buffer_states;
    lisa_audio_buffer_owner_t play_buffer_owner;
    uint8_t buffer_count;
    uint16_t buffer_samples;
    uint32_t buffer_size;

    /* 状态机 */
    play_state_t state;
    EventGroupHandle_t event;
    volatile bool producer_blocked;
    volatile bool recovery_pending;
    volatile uint32_t recovery_reasons;

#if defined(CONFIG_LISA_AUDIO_DIAGNOSTICS)
    volatile uint32_t tx_fifo_empty_count;
    volatile uint32_t tx_fifo_underrun_count;
#endif

#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
    /* Echo feature fields */
    void **echo_fifo;
    QueueHandle_t echo_free_queue;
    uint8_t *echo_buffer_states;
    lisa_audio_buffer_owner_t echo_buffer_owner;
    uint32_t echo_buffer_size;
    uint16_t echo_buffer_samples;
    uint8_t echo_buffer_count;
    volatile bool echo_recovery_pending;
    lisa_audio_ownership_diag_t echo_ownership_diag;
#if defined(CONFIG_LISA_AUDIO_DIAGNOSTICS)
    volatile uint32_t echo_free_pool_empty_count;
    volatile uint32_t echo_current_frame_drop_count;
    volatile uint32_t echo_buffer_state_error_count;
    volatile uint32_t echo_xfer_query_fail_count;
    volatile uint32_t echo_short_block_count;
    volatile uint32_t echo_buffer_address_mismatch_count;
    volatile uint32_t echo_reload_fail_count;
    volatile uint32_t echo_pool_rebuild_failure_count;
#endif
#endif

    bool initialized;
} lisa_audio_play_priv_t;

uint8_t audio_event_queue_depth_from_isr(audio_event_type_t type);

/* ===== Internal Function Prototypes ===== */

/* Record Functions */
int arcs_audio_record_init(lisa_audio_record_priv_t *priv);
int arcs_audio_record_deinit(lisa_audio_record_priv_t *priv);
int arcs_audio_record_config(lisa_audio_record_priv_t *priv, const lisa_audio_record_config_t *config);
int arcs_audio_record_control(lisa_audio_record_priv_t *priv, uint32_t cmd, void *arg);
int arcs_audio_record_rebuild_free_pool(lisa_audio_record_priv_t *priv);
bool arcs_audio_record_mark_reading(lisa_audio_record_priv_t *priv, void *buffer);
bool arcs_audio_record_release_buffer(lisa_audio_record_priv_t *priv, void *buffer);

/* Play Functions */
int arcs_audio_play_init(lisa_audio_play_priv_t *priv);
int arcs_audio_play_deinit(lisa_audio_play_priv_t *priv);
int arcs_audio_play_config(lisa_audio_play_priv_t *priv, const lisa_audio_play_config_t *config);
int arcs_audio_play_write(lisa_audio_play_priv_t *priv, const void *buffer, uint32_t samples);
int arcs_audio_play_get_buffer(lisa_audio_play_priv_t *priv, void **buffer, uint32_t timeout_ms);
int arcs_audio_play_control(lisa_audio_play_priv_t *priv, uint32_t cmd, void *arg);
int arcs_audio_play_rebuild_free_pool(lisa_audio_play_priv_t *priv);
bool arcs_audio_play_runtime_quiescent(lisa_audio_play_priv_t *priv);
bool arcs_audio_play_has_outstanding_borrow(lisa_audio_play_priv_t *priv);
bool arcs_audio_play_is_borrowed_buffer(lisa_audio_play_priv_t *priv,
                                        const void *buffer);
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
int arcs_audio_echo_rebuild_free_pool(lisa_audio_play_priv_t *priv);
bool arcs_audio_echo_mark_reading(lisa_audio_play_priv_t *priv, void *buffer);
bool arcs_audio_echo_release_buffer(lisa_audio_play_priv_t *priv, void *buffer);
#endif

audio_event_submit_result_t audio_submit_event_from_isr(
    internal_audio_event_t *event);
void audio_dispatch_recovery_from_isr(BaseType_t *yield);
