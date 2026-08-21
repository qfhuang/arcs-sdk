/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define LISA_AUDIO_DIAG_TRACE_CAPACITY       256u
#define LISA_AUDIO_DIAG_PEER_STABLE_COUNT    3u
#define LISA_AUDIO_DIAG_DEFAULT_POST_EVENTS 16u

typedef enum {
    LISA_AUDIO_DIAG_STREAM_RECORD = 0,
    LISA_AUDIO_DIAG_STREAM_ECHO,
    LISA_AUDIO_DIAG_STREAM_COUNT,
} lisa_audio_diag_stream_t;

typedef enum {
    LISA_AUDIO_DIAG_STATE_ARMED = 0,
    LISA_AUDIO_DIAG_STATE_TRIGGERED,
    LISA_AUDIO_DIAG_STATE_FROZEN,
} lisa_audio_diag_state_t;

typedef enum {
    LISA_AUDIO_DIAG_TRIGGER_NONE = 0,
    LISA_AUDIO_DIAG_TRIGGER_BOTH_DONE,
    LISA_AUDIO_DIAG_TRIGGER_TIMING,
    LISA_AUDIO_DIAG_TRIGGER_TRANSFER_FAILURE,
    LISA_AUDIO_DIAG_TRIGGER_SHORT_BLOCK,
    LISA_AUDIO_DIAG_TRIGGER_ADDRESS_MISMATCH,
    LISA_AUDIO_DIAG_TRIGGER_RELOAD_FAILURE,
    LISA_AUDIO_DIAG_TRIGGER_QUEUE_FULL,
    LISA_AUDIO_DIAG_TRIGGER_SEQUENCE_GAP,
    LISA_AUDIO_DIAG_TRIGGER_PEER_DELTA_CHANGE,
} lisa_audio_diag_trigger_reason_t;

enum {
    LISA_AUDIO_DIAG_FLAG_TRANSFER_FAIL = 1u << 0,
    LISA_AUDIO_DIAG_FLAG_SHORT_BLOCK = 1u << 1,
    LISA_AUDIO_DIAG_FLAG_ADDRESS_MISMATCH = 1u << 2,
    LISA_AUDIO_DIAG_FLAG_RELOAD_FAIL = 1u << 3,
    LISA_AUDIO_DIAG_FLAG_QUEUE_FULL = 1u << 4,
    LISA_AUDIO_DIAG_FLAG_SUBMIT_FAIL = 1u << 5,
    LISA_AUDIO_DIAG_FLAG_BOTH_DONE = 1u << 6,
    LISA_AUDIO_DIAG_FLAG_MARKER = 1u << 7,
};

enum {
    LISA_AUDIO_DIAG_EVENT_DROP_RECORD = 1u << 24,
    LISA_AUDIO_DIAG_EVENT_DROP_ECHO_PHASE = 1u << 25,
    LISA_AUDIO_DIAG_EVENT_DROP_ECHO_STALE = 1u << 26,
    LISA_AUDIO_DIAG_EVENT_DROP_COMPENSATION = 1u << 27,
    LISA_AUDIO_DIAG_EVENT_DROP_PHASE_CONFIG = 1u << 28,
    LISA_AUDIO_DIAG_EVENT_FREE_EXHAUSTION = 1u << 29,
    LISA_AUDIO_DIAG_EVENT_OWNERSHIP_INVALID = 1u << 30,
};

typedef struct {
    uint64_t timestamp_us;
    uint32_t sequence;
    uint32_t event_bits;
    uint32_t reported_addr;
    uint32_t expected_addr;
    uint16_t interval_us;
    uint16_t samples;
    int16_t peer_sequence_delta;
    uint8_t queue_depth;
    uint8_t flags;
} lisa_audio_diag_entry_t;

_Static_assert(sizeof(lisa_audio_diag_entry_t) == 32u,
               "audio diagnostic entry must be exactly 32 bytes");

typedef struct {
    lisa_audio_diag_stream_t stream;
    uint16_t slot;
    uint32_t sequence;
} lisa_audio_diag_token_t;

typedef struct {
    lisa_audio_diag_entry_t *storage;
    uint32_t next_sequence;
    uint64_t last_timestamp_us;
    uint64_t interval_total_us;
    uint32_t interval_count;
    uint32_t interval_min_us;
    uint32_t interval_max_us;
    uint16_t write_index;
    uint16_t count;
    int16_t peer_candidate_delta;
    int16_t peer_baseline_delta;
    uint8_t peer_candidate_count;
    bool has_last_timestamp;
    bool peer_baseline_valid;
} lisa_audio_diag_stream_state_t;

typedef struct {
    lisa_audio_diag_stream_state_t stream[LISA_AUDIO_DIAG_STREAM_COUNT];
    lisa_audio_diag_state_t state;
    lisa_audio_diag_trigger_reason_t trigger_reason;
    lisa_audio_diag_stream_t trigger_stream;
    uint32_t trigger_sequence;
    uint32_t post_trigger_remaining;
} lisa_audio_diag_core_t;

void lisa_audio_diag_core_init(lisa_audio_diag_core_t *core,
                               lisa_audio_diag_entry_t *record_storage,
                               lisa_audio_diag_entry_t *echo_storage);
void lisa_audio_diag_clear(lisa_audio_diag_core_t *core);
void lisa_audio_diag_arm(lisa_audio_diag_core_t *core);
void lisa_audio_diag_freeze(lisa_audio_diag_core_t *core);

lisa_audio_diag_token_t lisa_audio_diag_begin(lisa_audio_diag_core_t *core,
                                              lisa_audio_diag_stream_t stream,
                                              uint64_t timestamp_us,
                                              uint32_t event_bits,
                                              uint32_t expected_addr,
                                              uint16_t samples,
                                              uint8_t flags);
void lisa_audio_diag_complete(lisa_audio_diag_core_t *core,
                              lisa_audio_diag_token_t token);
lisa_audio_diag_token_t lisa_audio_diag_add_marker(
    lisa_audio_diag_core_t *core,
    lisa_audio_diag_stream_t stream,
    uint64_t timestamp_us,
    uint32_t marker,
    uint32_t marker_data);
bool lisa_audio_diag_token_valid(lisa_audio_diag_token_t token);
void lisa_audio_diag_update_transfer(lisa_audio_diag_core_t *core,
                                     lisa_audio_diag_token_t token,
                                     uint32_t reported_addr,
                                     uint16_t samples,
                                     uint8_t flags);
void lisa_audio_diag_update_submit(lisa_audio_diag_core_t *core,
                                   lisa_audio_diag_token_t token,
                                   uint8_t queue_depth,
                                   uint8_t flags);
void lisa_audio_diag_update_event_bits(lisa_audio_diag_core_t *core,
                                       lisa_audio_diag_token_t token,
                                       uint32_t event_bits);
void lisa_audio_diag_update_peer_delta(lisa_audio_diag_core_t *core,
                                       lisa_audio_diag_token_t token,
                                       int16_t peer_sequence_delta);
bool lisa_audio_diag_trigger(lisa_audio_diag_core_t *core,
                             lisa_audio_diag_trigger_reason_t reason,
                             lisa_audio_diag_token_t token,
                             uint32_t post_trigger_events);
size_t lisa_audio_diag_snapshot(const lisa_audio_diag_core_t *core,
                                lisa_audio_diag_stream_t stream,
                                lisa_audio_diag_entry_t *output,
                                size_t output_capacity);
