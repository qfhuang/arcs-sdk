/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>

#include "lisa_audio_buffer_owner.h"

typedef enum {
    LISA_AUDIO_COMPLETION_PUBLISH = 0,
    LISA_AUDIO_COMPLETION_REUSE_CURRENT,
    LISA_AUDIO_COMPLETION_RECOVER,
} lisa_audio_completion_action_t;

typedef enum {
    LISA_AUDIO_TX_COMPLETION_NONE = 0,
    LISA_AUDIO_TX_COMPLETION_ADVANCE,
    LISA_AUDIO_TX_COMPLETION_RECOVER,
} lisa_audio_tx_completion_action_t;

typedef struct {
    lisa_audio_completion_action_t action;
    void *reload_buffer;
    void *return_to_free;
} lisa_audio_completion_result_t;

static inline lisa_audio_tx_completion_action_t
lisa_audio_tx_completion_action(bool ping_done, bool pong_done)
{
    if (ping_done && pong_done) {
        return LISA_AUDIO_TX_COMPLETION_RECOVER;
    }
    return (ping_done || pong_done)
        ? LISA_AUDIO_TX_COMPLETION_ADVANCE
        : LISA_AUDIO_TX_COMPLETION_NONE;
}

static inline lisa_audio_completion_result_t lisa_audio_prepare_completion(
    lisa_audio_buffer_owner_t *owner, void *completed, void *replacement,
    bool frame_valid, bool completion_ambiguous)
{
    lisa_audio_completion_result_t result = {
        .action = LISA_AUDIO_COMPLETION_RECOVER,
        .reload_buffer = NULL,
        .return_to_free = replacement,
    };

    if (completion_ambiguous) {
        return result;
    }

    if (!frame_valid) {
        if (lisa_audio_buffer_transition(
                owner, completed, LISA_AUDIO_BUFFER_DMA,
                LISA_AUDIO_BUFFER_DMA)) {
            result.action = LISA_AUDIO_COMPLETION_REUSE_CURRENT;
            result.reload_buffer = completed;
        }
        return result;
    }

    if (replacement == NULL) {
        result.return_to_free = NULL;
        if (lisa_audio_buffer_transition(
                owner, completed, LISA_AUDIO_BUFFER_DMA,
                LISA_AUDIO_BUFFER_DMA)) {
            result.action = LISA_AUDIO_COMPLETION_REUSE_CURRENT;
            result.reload_buffer = completed;
        }
        return result;
    }

    if (!lisa_audio_buffer_transition(
            owner, replacement, LISA_AUDIO_BUFFER_FREE,
            LISA_AUDIO_BUFFER_DMA)) {
        int replacement_index = lisa_audio_buffer_index(owner, replacement);
        if (replacement_index < 0 ||
            owner->states[replacement_index] != LISA_AUDIO_BUFFER_FREE) {
            result.return_to_free = NULL;
        }
        return result;
    }

    if (!lisa_audio_buffer_transition(
            owner, completed, LISA_AUDIO_BUFFER_DMA,
            LISA_AUDIO_BUFFER_READY)) {
        result.return_to_free = NULL;
        if (lisa_audio_buffer_transition(
                owner, replacement, LISA_AUDIO_BUFFER_DMA,
                LISA_AUDIO_BUFFER_FREE)) {
            result.return_to_free = replacement;
        }
        return result;
    }

    result.action = LISA_AUDIO_COMPLETION_PUBLISH;
    result.reload_buffer = replacement;
    result.return_to_free = NULL;
    return result;
}

/* DMA ownership may be released only after HAL confirms the abort. */
static inline bool lisa_audio_abort_releases_dma(bool abort_succeeded)
{
    return abort_succeeded;
}

static inline bool lisa_audio_reload_requires_recovery(bool reload_succeeded)
{
    return !reload_succeeded;
}
