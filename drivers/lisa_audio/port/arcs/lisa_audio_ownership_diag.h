/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "lisa_audio_buffer_owner.h"

#define LISA_AUDIO_BUFFER_STATE_UNKNOWN UINT8_MAX
#define LISA_AUDIO_OWNERSHIP_SITE_CAPTURING UINT32_MAX

typedef enum {
    LISA_AUDIO_OWNERSHIP_NONE = 0,
    LISA_AUDIO_OWNERSHIP_RETURN_STATE,
    LISA_AUDIO_OWNERSHIP_FREE_QUEUE_RETURN,
    LISA_AUDIO_OWNERSHIP_COMPLETED_WHILE_STOPPED,
    LISA_AUDIO_OWNERSHIP_COMPLETED_NULL,
    LISA_AUDIO_OWNERSHIP_COMPLETED_OUTSIDE_POOL,
    LISA_AUDIO_OWNERSHIP_REPLACEMENT_NOT_FREE,
    LISA_AUDIO_OWNERSHIP_COMPLETED_NOT_DMA,
    LISA_AUDIO_OWNERSHIP_DISPATCH_NOT_READY,
    LISA_AUDIO_OWNERSHIP_DISPATCH_NOT_READING,
    LISA_AUDIO_OWNERSHIP_START_DUPLICATE,
    LISA_AUDIO_OWNERSHIP_START_NOT_FREE,
    LISA_AUDIO_OWNERSHIP_STOP_RETURN,
} lisa_audio_ownership_site_t;

typedef struct {
    volatile uint32_t site;
    uintptr_t completed_addr;
    uintptr_t replacement_addr;
    uint32_t dma_event;
    uint8_t completed_state;
    uint8_t replacement_state;
    uint8_t ready_depth;
    uint8_t free_depth;
} lisa_audio_ownership_diag_t;

static inline uint8_t lisa_audio_ownership_buffer_state(
    const lisa_audio_buffer_owner_t *owner, const void *buffer)
{
    int index = lisa_audio_buffer_index(owner, buffer);
    return index < 0 ? LISA_AUDIO_BUFFER_STATE_UNKNOWN
                     : owner->states[index];
}

static inline bool lisa_audio_ownership_diag_capture(
    lisa_audio_ownership_diag_t *diag, lisa_audio_ownership_site_t site,
    const lisa_audio_buffer_owner_t *owner, const void *completed,
    const void *replacement, uint32_t dma_event, uint8_t ready_depth,
    uint8_t free_depth)
{
    if (diag == NULL || site == LISA_AUDIO_OWNERSHIP_NONE) {
        return false;
    }

    uint32_t expected = LISA_AUDIO_OWNERSHIP_NONE;
    if (!__atomic_compare_exchange_n(
            &diag->site, &expected, LISA_AUDIO_OWNERSHIP_SITE_CAPTURING,
            false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        return false;
    }

    diag->completed_addr = (uintptr_t)completed;
    diag->replacement_addr = (uintptr_t)replacement;
    diag->dma_event = dma_event;
    diag->completed_state =
        lisa_audio_ownership_buffer_state(owner, completed);
    diag->replacement_state =
        lisa_audio_ownership_buffer_state(owner, replacement);
    diag->ready_depth = ready_depth;
    diag->free_depth = free_depth;
    __atomic_store_n(&diag->site, (uint32_t)site, __ATOMIC_RELEASE);
    return true;
}

static inline uint32_t lisa_audio_ownership_diag_site(
    const lisa_audio_ownership_diag_t *diag)
{
    return diag == NULL
               ? LISA_AUDIO_OWNERSHIP_NONE
               : __atomic_load_n(&diag->site, __ATOMIC_ACQUIRE);
}

static inline void lisa_audio_ownership_diag_clear(
    lisa_audio_ownership_diag_t *diag)
{
    if (diag != NULL) {
        __atomic_store_n(&diag->site, LISA_AUDIO_OWNERSHIP_NONE,
                         __ATOMIC_RELEASE);
    }
}

static inline const char *lisa_audio_ownership_site_name(uint32_t site)
{
    switch (site) {
    case LISA_AUDIO_OWNERSHIP_RETURN_STATE:
        return "return_state";
    case LISA_AUDIO_OWNERSHIP_FREE_QUEUE_RETURN:
        return "free_queue_return";
    case LISA_AUDIO_OWNERSHIP_COMPLETED_WHILE_STOPPED:
        return "completed_while_stopped";
    case LISA_AUDIO_OWNERSHIP_COMPLETED_NULL:
        return "completed_null";
    case LISA_AUDIO_OWNERSHIP_COMPLETED_OUTSIDE_POOL:
        return "completed_outside_pool";
    case LISA_AUDIO_OWNERSHIP_REPLACEMENT_NOT_FREE:
        return "replacement_not_free";
    case LISA_AUDIO_OWNERSHIP_COMPLETED_NOT_DMA:
        return "completed_not_dma";
    case LISA_AUDIO_OWNERSHIP_DISPATCH_NOT_READY:
        return "dispatch_not_ready";
    case LISA_AUDIO_OWNERSHIP_DISPATCH_NOT_READING:
        return "dispatch_not_reading";
    case LISA_AUDIO_OWNERSHIP_START_DUPLICATE:
        return "start_duplicate";
    case LISA_AUDIO_OWNERSHIP_START_NOT_FREE:
        return "start_not_free";
    case LISA_AUDIO_OWNERSHIP_STOP_RETURN:
        return "stop_return";
    default:
        return "unknown";
    }
}

static inline const char *lisa_audio_buffer_state_name(uint8_t state)
{
    switch (state) {
    case LISA_AUDIO_BUFFER_FREE:
        return "free";
    case LISA_AUDIO_BUFFER_BORROWED:
        return "borrowed";
    case LISA_AUDIO_BUFFER_DMA:
        return "dma";
    case LISA_AUDIO_BUFFER_READY:
        return "ready";
    case LISA_AUDIO_BUFFER_READING:
        return "reading";
    default:
        return "unknown";
    }
}
