/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "lisa_audio_diag_core.h"

#include <limits.h>
#include <string.h>

static const lisa_audio_diag_token_t invalid_token = {
    .stream = LISA_AUDIO_DIAG_STREAM_COUNT,
    .slot = UINT16_MAX,
    .sequence = 0,
};

static void reset_peer_state(lisa_audio_diag_stream_state_t *stream)
{
    stream->peer_candidate_delta = 0;
    stream->peer_baseline_delta = 0;
    stream->peer_candidate_count = 0;
    stream->peer_baseline_valid = false;
}

static lisa_audio_diag_entry_t *entry_for_token(lisa_audio_diag_core_t *core,
                                                lisa_audio_diag_token_t token)
{
    if (core == NULL || !lisa_audio_diag_token_valid(token)) {
        return NULL;
    }

    lisa_audio_diag_stream_state_t *stream = &core->stream[token.stream];
    lisa_audio_diag_entry_t *entry = &stream->storage[token.slot];
    return entry->sequence == token.sequence ? entry : NULL;
}

void lisa_audio_diag_core_init(lisa_audio_diag_core_t *core,
                               lisa_audio_diag_entry_t *record_storage,
                               lisa_audio_diag_entry_t *echo_storage)
{
    memset(core, 0, sizeof(*core));
    core->stream[LISA_AUDIO_DIAG_STREAM_RECORD].storage = record_storage;
    core->stream[LISA_AUDIO_DIAG_STREAM_ECHO].storage = echo_storage;
    lisa_audio_diag_clear(core);
}

void lisa_audio_diag_clear(lisa_audio_diag_core_t *core)
{
    lisa_audio_diag_entry_t *storage[LISA_AUDIO_DIAG_STREAM_COUNT];

    core->state = LISA_AUDIO_DIAG_STATE_FROZEN;
    for (size_t i = 0; i < LISA_AUDIO_DIAG_STREAM_COUNT; ++i) {
        storage[i] = core->stream[i].storage;
        memset(storage[i], 0,
               sizeof(lisa_audio_diag_entry_t) * LISA_AUDIO_DIAG_TRACE_CAPACITY);
        memset(&core->stream[i], 0, sizeof(core->stream[i]));
        core->stream[i].storage = storage[i];
    }
    core->trigger_reason = LISA_AUDIO_DIAG_TRIGGER_NONE;
    core->trigger_stream = LISA_AUDIO_DIAG_STREAM_RECORD;
    core->trigger_sequence = 0;
    core->post_trigger_remaining = 0;
    core->state = LISA_AUDIO_DIAG_STATE_ARMED;
}

void lisa_audio_diag_arm(lisa_audio_diag_core_t *core)
{
    core->state = LISA_AUDIO_DIAG_STATE_ARMED;
    core->trigger_reason = LISA_AUDIO_DIAG_TRIGGER_NONE;
    core->trigger_stream = LISA_AUDIO_DIAG_STREAM_RECORD;
    core->trigger_sequence = 0;
    core->post_trigger_remaining = 0;
    for (size_t i = 0; i < LISA_AUDIO_DIAG_STREAM_COUNT; ++i) {
        core->stream[i].last_timestamp_us = 0;
        core->stream[i].has_last_timestamp = false;
        reset_peer_state(&core->stream[i]);
    }
}

void lisa_audio_diag_freeze(lisa_audio_diag_core_t *core)
{
    core->state = LISA_AUDIO_DIAG_STATE_FROZEN;
    core->post_trigger_remaining = 0;
}

bool lisa_audio_diag_token_valid(lisa_audio_diag_token_t token)
{
    return token.stream < LISA_AUDIO_DIAG_STREAM_COUNT &&
           token.slot < LISA_AUDIO_DIAG_TRACE_CAPACITY && token.sequence != 0;
}

lisa_audio_diag_token_t lisa_audio_diag_begin(lisa_audio_diag_core_t *core,
                                              lisa_audio_diag_stream_t stream_id,
                                              uint64_t timestamp_us,
                                              uint32_t event_bits,
                                              uint32_t expected_addr,
                                              uint16_t samples,
                                              uint8_t flags)
{
    if (core == NULL || stream_id >= LISA_AUDIO_DIAG_STREAM_COUNT ||
        core->state == LISA_AUDIO_DIAG_STATE_FROZEN) {
        return invalid_token;
    }

    lisa_audio_diag_stream_state_t *stream = &core->stream[stream_id];
    uint16_t slot = stream->write_index;
    lisa_audio_diag_entry_t *entry = &stream->storage[slot];
    uint32_t interval_us = 0;

    if (stream->has_last_timestamp && timestamp_us >= stream->last_timestamp_us) {
        uint64_t interval = timestamp_us - stream->last_timestamp_us;
        interval_us = interval > UINT32_MAX ? UINT32_MAX : (uint32_t)interval;
        stream->interval_total_us += interval;
        stream->interval_count++;
        if (stream->interval_count == 1u || interval_us < stream->interval_min_us) {
            stream->interval_min_us = interval_us;
        }
        if (interval_us > stream->interval_max_us) {
            stream->interval_max_us = interval_us;
        }
    }
    stream->last_timestamp_us = timestamp_us;
    stream->has_last_timestamp = true;

    memset(entry, 0, sizeof(*entry));
    entry->timestamp_us = timestamp_us;
    entry->sequence = ++stream->next_sequence;
    entry->event_bits = event_bits;
    entry->expected_addr = expected_addr;
    entry->interval_us = interval_us > UINT16_MAX ? UINT16_MAX : (uint16_t)interval_us;
    entry->samples = samples;
    entry->flags = flags;

    stream->write_index = (uint16_t)((slot + 1u) % LISA_AUDIO_DIAG_TRACE_CAPACITY);
    if (stream->count < LISA_AUDIO_DIAG_TRACE_CAPACITY) {
        stream->count++;
    }

    lisa_audio_diag_token_t token = {
        .stream = stream_id,
        .slot = slot,
        .sequence = entry->sequence,
    };

    return token;
}

void lisa_audio_diag_complete(lisa_audio_diag_core_t *core,
                              lisa_audio_diag_token_t token)
{
    if (core == NULL || core->state != LISA_AUDIO_DIAG_STATE_TRIGGERED ||
        core->post_trigger_remaining == 0u ||
        !lisa_audio_diag_token_valid(token)) {
        return;
    }

    if (token.stream == core->trigger_stream &&
        token.sequence == core->trigger_sequence) {
        return;
    }

    if (--core->post_trigger_remaining == 0u) {
        lisa_audio_diag_freeze(core);
    }
}

lisa_audio_diag_token_t lisa_audio_diag_add_marker(
    lisa_audio_diag_core_t *core,
    lisa_audio_diag_stream_t stream_id,
    uint64_t timestamp_us,
    uint32_t marker,
    uint32_t marker_data)
{
    if (core == NULL || stream_id >= LISA_AUDIO_DIAG_STREAM_COUNT ||
        core->state == LISA_AUDIO_DIAG_STATE_FROZEN) {
        return invalid_token;
    }

    lisa_audio_diag_stream_state_t *stream = &core->stream[stream_id];
    uint16_t slot = stream->write_index;
    lisa_audio_diag_entry_t *entry = &stream->storage[slot];
    memset(entry, 0, sizeof(*entry));
    entry->timestamp_us = timestamp_us;
    entry->sequence = stream->next_sequence;
    entry->event_bits = marker;
    entry->expected_addr = marker_data;
    entry->flags = LISA_AUDIO_DIAG_FLAG_MARKER;

    stream->write_index = (uint16_t)((slot + 1u) % LISA_AUDIO_DIAG_TRACE_CAPACITY);
    if (stream->count < LISA_AUDIO_DIAG_TRACE_CAPACITY) {
        stream->count++;
    }
    return (lisa_audio_diag_token_t){
        .stream = stream_id,
        .slot = slot,
        .sequence = entry->sequence,
    };
}

void lisa_audio_diag_update_transfer(lisa_audio_diag_core_t *core,
                                     lisa_audio_diag_token_t token,
                                     uint32_t reported_addr,
                                     uint16_t samples,
                                     uint8_t flags)
{
    lisa_audio_diag_entry_t *entry = entry_for_token(core, token);
    if (entry != NULL && core->state != LISA_AUDIO_DIAG_STATE_FROZEN) {
        entry->reported_addr = reported_addr;
        entry->samples = samples;
        entry->flags |= flags;
    }
}

void lisa_audio_diag_update_submit(lisa_audio_diag_core_t *core,
                                   lisa_audio_diag_token_t token,
                                   uint8_t queue_depth,
                                   uint8_t flags)
{
    lisa_audio_diag_entry_t *entry = entry_for_token(core, token);
    if (entry != NULL && core->state != LISA_AUDIO_DIAG_STATE_FROZEN) {
        entry->queue_depth = queue_depth;
        entry->flags |= flags;
    }
}

void lisa_audio_diag_update_event_bits(lisa_audio_diag_core_t *core,
                                       lisa_audio_diag_token_t token,
                                       uint32_t event_bits)
{
    lisa_audio_diag_entry_t *entry = entry_for_token(core, token);
    if (entry != NULL && core->state != LISA_AUDIO_DIAG_STATE_FROZEN) {
        entry->event_bits |= event_bits;
    }
}

bool lisa_audio_diag_trigger(lisa_audio_diag_core_t *core,
                             lisa_audio_diag_trigger_reason_t reason,
                             lisa_audio_diag_token_t token,
                             uint32_t post_trigger_events)
{
    if (core == NULL || core->state != LISA_AUDIO_DIAG_STATE_ARMED ||
        reason == LISA_AUDIO_DIAG_TRIGGER_NONE) {
        return false;
    }

    core->trigger_reason = reason;
    core->trigger_stream = lisa_audio_diag_token_valid(token)
                               ? token.stream
                               : LISA_AUDIO_DIAG_STREAM_RECORD;
    core->trigger_sequence = lisa_audio_diag_token_valid(token) ? token.sequence : 0u;
    core->post_trigger_remaining = post_trigger_events;
    core->state = post_trigger_events == 0u ? LISA_AUDIO_DIAG_STATE_FROZEN
                                            : LISA_AUDIO_DIAG_STATE_TRIGGERED;
    return true;
}

void lisa_audio_diag_update_peer_delta(lisa_audio_diag_core_t *core,
                                       lisa_audio_diag_token_t token,
                                       int16_t peer_sequence_delta)
{
    lisa_audio_diag_entry_t *entry = entry_for_token(core, token);
    if (entry == NULL || core->state == LISA_AUDIO_DIAG_STATE_FROZEN) {
        return;
    }
    entry->peer_sequence_delta = peer_sequence_delta;

    lisa_audio_diag_stream_state_t *stream = &core->stream[token.stream];
    if (stream->peer_baseline_valid) {
        if (peer_sequence_delta != stream->peer_baseline_delta) {
            lisa_audio_diag_trigger(core, LISA_AUDIO_DIAG_TRIGGER_PEER_DELTA_CHANGE,
                                    token, LISA_AUDIO_DIAG_DEFAULT_POST_EVENTS);
        }
        return;
    }

    if (stream->peer_candidate_count == 0u ||
        stream->peer_candidate_delta != peer_sequence_delta) {
        stream->peer_candidate_delta = peer_sequence_delta;
        stream->peer_candidate_count = 1u;
        return;
    }

    stream->peer_candidate_count++;
    if (stream->peer_candidate_count >= LISA_AUDIO_DIAG_PEER_STABLE_COUNT) {
        stream->peer_baseline_delta = stream->peer_candidate_delta;
        stream->peer_baseline_valid = true;
    }
}

size_t lisa_audio_diag_snapshot(const lisa_audio_diag_core_t *core,
                                lisa_audio_diag_stream_t stream_id,
                                lisa_audio_diag_entry_t *output,
                                size_t output_capacity)
{
    if (core == NULL || output == NULL || stream_id >= LISA_AUDIO_DIAG_STREAM_COUNT) {
        return 0;
    }

    const lisa_audio_diag_stream_state_t *stream = &core->stream[stream_id];
    size_t count = stream->count < output_capacity ? stream->count : output_capacity;
    size_t oldest = stream->count == LISA_AUDIO_DIAG_TRACE_CAPACITY
                        ? stream->write_index
                        : 0u;
    size_t skip = stream->count - count;
    oldest = (oldest + skip) % LISA_AUDIO_DIAG_TRACE_CAPACITY;

    for (size_t i = 0; i < count; ++i) {
        output[i] = stream->storage[(oldest + i) % LISA_AUDIO_DIAG_TRACE_CAPACITY];
    }
    return count;
}
