/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef LISA_AUDIO_PAIRING_H
#define LISA_AUDIO_PAIRING_H

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    LISA_AUDIO_PAIR_READY = 0,
    LISA_AUDIO_PAIR_DROP_RECORD,
    LISA_AUDIO_PAIR_DROP_ECHO,
} lisa_audio_pair_action_t;

typedef struct {
    uint32_t wait_start_ms;
    bool waiting;
} lisa_audio_pair_wait_tracker_t;

typedef enum {
    LISA_AUDIO_PAIR_WAIT_NONE = 0,
    LISA_AUDIO_PAIR_WAIT,
    LISA_AUDIO_PAIR_WAIT_RECOVER,
} lisa_audio_pair_wait_action_t;

static inline lisa_audio_pair_wait_action_t lisa_audio_pair_wait_update(
    lisa_audio_pair_wait_tracker_t *tracker, bool record_ready,
    bool echo_ready, uint32_t now_ms, uint32_t timeout_ms)
{
    if (record_ready && echo_ready) {
        tracker->waiting = false;
        return LISA_AUDIO_PAIR_WAIT_NONE;
    }

    if (!tracker->waiting) {
        tracker->wait_start_ms = now_ms;
        tracker->waiting = true;
        return LISA_AUDIO_PAIR_WAIT;
    }

    return (uint32_t)(now_ms - tracker->wait_start_ms) >= timeout_ms
               ? LISA_AUDIO_PAIR_WAIT_RECOVER
               : LISA_AUDIO_PAIR_WAIT;
}

static inline lisa_audio_pair_action_t lisa_audio_pair_action(
    uint64_t record_timestamp, uint64_t echo_timestamp,
    uint64_t pairing_window_us)
{
    if (echo_timestamp < record_timestamp) {
        return LISA_AUDIO_PAIR_DROP_ECHO;
    }

    uint64_t echo_timestamp_lead_us = echo_timestamp - record_timestamp;
    if (echo_timestamp_lead_us >= pairing_window_us) {
        return LISA_AUDIO_PAIR_DROP_RECORD;
    }

    return LISA_AUDIO_PAIR_READY;
}

static inline lisa_audio_pair_action_t lisa_audio_pair_action_for_mode(
    bool timestamp_sync_enabled, uint64_t record_timestamp,
    uint64_t echo_timestamp, uint64_t pairing_window_us)
{
    if (!timestamp_sync_enabled) {
        return LISA_AUDIO_PAIR_READY;
    }
    return lisa_audio_pair_action(record_timestamp, echo_timestamp,
                                  pairing_window_us);
}

static inline uint64_t lisa_audio_timestamp_distance_us(
    uint64_t first_timestamp, uint64_t second_timestamp)
{
    return first_timestamp >= second_timestamp
               ? first_timestamp - second_timestamp
               : second_timestamp - first_timestamp;
}

#endif /* LISA_AUDIO_PAIRING_H */
