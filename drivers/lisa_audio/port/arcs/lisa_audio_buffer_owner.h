/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    LISA_AUDIO_BUFFER_FREE = 0,
    LISA_AUDIO_BUFFER_BORROWED,
    LISA_AUDIO_BUFFER_DMA,
    LISA_AUDIO_BUFFER_READY,
    LISA_AUDIO_BUFFER_READING,
} lisa_audio_buffer_state_t;

typedef struct {
    void *const *buffers;
    uint8_t *states;
    uint8_t count;
} lisa_audio_buffer_owner_t;

/*
 * These helpers are not thread-safe. Queue handoff or caller serialization
 * must protect ownership transitions. State counts may only be read while the
 * owner is quiescent or protected by the same serialization mechanism.
 */
static inline bool lisa_audio_buffer_owner_init(
    lisa_audio_buffer_owner_t *owner, void *const *buffers,
    uint8_t *states, uint8_t count)
{
    if (owner == NULL) {
        return false;
    }

    owner->buffers = NULL;
    owner->states = NULL;
    owner->count = 0;

    if (count == 0) {
        return true;
    }

    if (buffers == NULL || states == NULL) {
        return false;
    }

    for (uint8_t i = 0; i < count; ++i) {
        if (buffers[i] == NULL) {
            return false;
        }
        for (uint8_t j = 0; j < i; ++j) {
            if (buffers[i] == buffers[j]) {
                return false;
            }
        }
    }

    for (uint8_t i = 0; i < count; ++i) {
        states[i] = LISA_AUDIO_BUFFER_FREE;
    }

    owner->buffers = buffers;
    owner->states = states;
    owner->count = count;
    return true;
}

static inline int lisa_audio_buffer_index(
    const lisa_audio_buffer_owner_t *owner, const void *buffer)
{
    if (owner == NULL || buffer == NULL) {
        return -1;
    }

    for (uint8_t i = 0; i < owner->count; ++i) {
        if (owner->buffers[i] == buffer) {
            return (int)i;
        }
    }

    return -1;
}

static inline bool lisa_audio_buffer_transition(
    lisa_audio_buffer_owner_t *owner, const void *buffer,
    lisa_audio_buffer_state_t expected, lisa_audio_buffer_state_t next)
{
    switch (expected) {
    case LISA_AUDIO_BUFFER_FREE:
        if (next != LISA_AUDIO_BUFFER_BORROWED &&
            next != LISA_AUDIO_BUFFER_DMA &&
            next != LISA_AUDIO_BUFFER_READY) {
            return false;
        }
        break;
    case LISA_AUDIO_BUFFER_BORROWED:
        if (next != LISA_AUDIO_BUFFER_FREE &&
            next != LISA_AUDIO_BUFFER_READY) {
            return false;
        }
        break;
    case LISA_AUDIO_BUFFER_DMA:
        if (next != LISA_AUDIO_BUFFER_FREE &&
            next != LISA_AUDIO_BUFFER_DMA &&
            next != LISA_AUDIO_BUFFER_READY) {
            return false;
        }
        break;
    case LISA_AUDIO_BUFFER_READY:
        if (next != LISA_AUDIO_BUFFER_FREE &&
            next != LISA_AUDIO_BUFFER_DMA &&
            next != LISA_AUDIO_BUFFER_READING) {
            return false;
        }
        break;
    case LISA_AUDIO_BUFFER_READING:
        if (next != LISA_AUDIO_BUFFER_FREE) {
            return false;
        }
        break;
    default:
        return false;
    }

    int index = lisa_audio_buffer_index(owner, buffer);

    if (index < 0 || owner->states[index] != (uint8_t)expected) {
        return false;
    }

    owner->states[index] = (uint8_t)next;
    return true;
}

static inline uint8_t lisa_audio_buffer_count_state(
    const lisa_audio_buffer_owner_t *owner, lisa_audio_buffer_state_t state)
{
    uint8_t count = 0;

    if (owner == NULL || owner->states == NULL) {
        return 0;
    }

    for (uint8_t i = 0; i < owner->count; ++i) {
        if (owner->states[i] == (uint8_t)state) {
            ++count;
        }
    }

    return count;
}
