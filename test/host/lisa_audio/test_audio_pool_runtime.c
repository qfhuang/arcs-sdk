/*
 * Copyright (c) 2026, LISTENAI
 * SPDX-License-Identifier: Apache-2.0
 */

#include "unity.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "lisa_audio_buffer_owner.h"
#include "lisa_audio_completion.h"
#include "lisa_audio_pairing.h"

#define POOL_COUNT 32u

typedef struct {
    void *buffers[POOL_COUNT];
    uint8_t states[POOL_COUNT];
    lisa_audio_buffer_owner_t owner;
    void *free[POOL_COUNT];
    size_t free_head;
    size_t free_count;
    void *ready[POOL_COUNT];
    uint64_t timestamps[POOL_COUNT];
    size_t ready_head;
    size_t ready_count;
} stream_model_t;

static void assert_invariant(const stream_model_t *stream)
{
    unsigned free_count = lisa_audio_buffer_count_state(
        &stream->owner, LISA_AUDIO_BUFFER_FREE);
    unsigned ready_count = lisa_audio_buffer_count_state(
        &stream->owner, LISA_AUDIO_BUFFER_READY);
    unsigned dma_count = lisa_audio_buffer_count_state(
        &stream->owner, LISA_AUDIO_BUFFER_DMA);
    unsigned reading_count = lisa_audio_buffer_count_state(
        &stream->owner, LISA_AUDIO_BUFFER_READING);

    TEST_ASSERT_EQUAL_UINT(POOL_COUNT,
                           free_count + ready_count + dma_count + reading_count);
    TEST_ASSERT_EQUAL_UINT(stream->free_count, free_count);
    TEST_ASSERT_EQUAL_UINT(stream->ready_count, ready_count);

    for (size_t i = 0; i < stream->free_count; ++i) {
        size_t index = (stream->free_head + i) % POOL_COUNT;
        int owner_index = lisa_audio_buffer_index(
            &stream->owner, stream->free[index]);
        TEST_ASSERT_GREATER_OR_EQUAL_INT(0, owner_index);
        TEST_ASSERT_EQUAL_INT(LISA_AUDIO_BUFFER_FREE,
                              stream->states[owner_index]);
        for (size_t j = i + 1u; j < stream->free_count; ++j) {
            size_t other = (stream->free_head + j) % POOL_COUNT;
            TEST_ASSERT_NOT_EQUAL(stream->free[index], stream->free[other]);
        }
    }

    for (size_t i = 0; i < stream->ready_count; ++i) {
        size_t index = (stream->ready_head + i) % POOL_COUNT;
        int owner_index = lisa_audio_buffer_index(
            &stream->owner, stream->ready[index]);
        TEST_ASSERT_GREATER_OR_EQUAL_INT(0, owner_index);
        TEST_ASSERT_EQUAL_INT(LISA_AUDIO_BUFFER_READY,
                              stream->states[owner_index]);
        for (size_t j = i + 1u; j < stream->ready_count; ++j) {
            size_t other = (stream->ready_head + j) % POOL_COUNT;
            TEST_ASSERT_NOT_EQUAL(stream->ready[index], stream->ready[other]);
        }
    }
}

static void free_push(stream_model_t *stream, void *buffer)
{
    size_t tail = (stream->free_head + stream->free_count) % POOL_COUNT;
    TEST_ASSERT_LESS_THAN_UINT(POOL_COUNT, stream->free_count);
    stream->free[tail] = buffer;
    ++stream->free_count;
}

static void *free_pop(stream_model_t *stream)
{
    if (stream->free_count == 0u) {
        return NULL;
    }
    void *buffer = stream->free[stream->free_head];
    stream->free_head = (stream->free_head + 1u) % POOL_COUNT;
    --stream->free_count;
    return buffer;
}

static void stream_start(stream_model_t *stream, uintptr_t base)
{
    memset(stream, 0, sizeof(*stream));
    for (uintptr_t i = 0; i < POOL_COUNT; ++i) {
        stream->buffers[i] = (void *)(base + i * 0x200u);
    }
    TEST_ASSERT_TRUE(lisa_audio_buffer_owner_init(
        &stream->owner, stream->buffers, stream->states, POOL_COUNT));
    for (size_t i = 0; i < POOL_COUNT; ++i) {
        free_push(stream, stream->buffers[i]);
    }
    void *first = free_pop(stream);
    void *second = free_pop(stream);
    TEST_ASSERT_TRUE(lisa_audio_buffer_transition(
        &stream->owner, first, LISA_AUDIO_BUFFER_FREE,
        LISA_AUDIO_BUFFER_DMA));
    TEST_ASSERT_TRUE(lisa_audio_buffer_transition(
        &stream->owner, second, LISA_AUDIO_BUFFER_FREE,
        LISA_AUDIO_BUFFER_DMA));
    assert_invariant(stream);
}

static void *find_state(stream_model_t *stream, lisa_audio_buffer_state_t state)
{
    for (size_t i = 0; i < POOL_COUNT; ++i) {
        if (stream->states[i] == (uint8_t)state) {
            return stream->buffers[i];
        }
    }
    return NULL;
}

static void ready_push(stream_model_t *stream, void *buffer, uint64_t timestamp)
{
    size_t tail = (stream->ready_head + stream->ready_count) % POOL_COUNT;
    TEST_ASSERT_LESS_THAN_UINT(POOL_COUNT, stream->ready_count);
    stream->ready[tail] = buffer;
    stream->timestamps[tail] = timestamp;
    ++stream->ready_count;
}

static void release_ready_head(stream_model_t *stream)
{
    TEST_ASSERT_NOT_EQUAL(0u, stream->ready_count);
    void *buffer = stream->ready[stream->ready_head];
    TEST_ASSERT_TRUE(lisa_audio_buffer_transition(
        &stream->owner, buffer, LISA_AUDIO_BUFFER_READY,
        LISA_AUDIO_BUFFER_READING));
    TEST_ASSERT_TRUE(lisa_audio_buffer_transition(
        &stream->owner, buffer, LISA_AUDIO_BUFFER_READING,
        LISA_AUDIO_BUFFER_FREE));
    free_push(stream, buffer);
    stream->ready_head = (stream->ready_head + 1u) % POOL_COUNT;
    --stream->ready_count;
    assert_invariant(stream);
}

static lisa_audio_completion_action_t stream_complete(
    stream_model_t *stream, bool frame_valid, uint64_t timestamp)
{
    void *completed = find_state(stream, LISA_AUDIO_BUFFER_DMA);
    void *replacement = frame_valid ? free_pop(stream) : NULL;
    TEST_ASSERT_NOT_NULL(completed);

    lisa_audio_completion_result_t result = lisa_audio_prepare_completion(
        &stream->owner, completed, replacement, frame_valid, false);
    if (result.action == LISA_AUDIO_COMPLETION_PUBLISH) {
        ready_push(stream, completed, timestamp);
    } else if (result.return_to_free != NULL) {
        free_push(stream, result.return_to_free);
    }
    assert_invariant(stream);
    return result.action;
}

static void recover_after_reload_failure(stream_model_t *stream, bool abort_ok)
{
    uint8_t before[POOL_COUNT];
    memcpy(before, stream->states, sizeof(before));

    if (!lisa_audio_abort_releases_dma(abort_ok)) {
        TEST_ASSERT_EQUAL_UINT8_ARRAY(before, stream->states, POOL_COUNT);
        assert_invariant(stream);
        return;
    }

    while (stream->ready_count != 0u) {
        release_ready_head(stream);
    }
    for (size_t i = 0; i < POOL_COUNT; ++i) {
        if (stream->states[i] == LISA_AUDIO_BUFFER_DMA) {
            TEST_ASSERT_TRUE(lisa_audio_buffer_transition(
                &stream->owner, stream->buffers[i], LISA_AUDIO_BUFFER_DMA,
                LISA_AUDIO_BUFFER_FREE));
            free_push(stream, stream->buffers[i]);
        }
    }
    for (unsigned i = 0; i < 2u; ++i) {
        void *buffer = free_pop(stream);
        TEST_ASSERT_NOT_NULL(buffer);
        TEST_ASSERT_TRUE(lisa_audio_buffer_transition(
            &stream->owner, buffer, LISA_AUDIO_BUFFER_FREE,
            LISA_AUDIO_BUFFER_DMA));
    }
    assert_invariant(stream);
}

static void dispatch_once(stream_model_t *record, stream_model_t *echo,
                          bool timestamp_sync_enabled)
{
    if (record->ready_count == 0u || echo->ready_count == 0u) {
        return;
    }

    uint64_t record_timestamp = record->timestamps[record->ready_head];
    uint64_t echo_timestamp = echo->timestamps[echo->ready_head];
    switch (lisa_audio_pair_action_for_mode(timestamp_sync_enabled,
                                            record_timestamp, echo_timestamp,
                                            16000u)) {
    case LISA_AUDIO_PAIR_READY:
        release_ready_head(record);
        release_ready_head(echo);
        break;
    case LISA_AUDIO_PAIR_DROP_RECORD:
        release_ready_head(record);
        break;
    case LISA_AUDIO_PAIR_DROP_ECHO:
        release_ready_head(echo);
        break;
    }
}

void test_pool_reuses_current_dma_buffer_when_free_is_empty(void)
{
    stream_model_t record;
    stream_start(&record, 0x10000u);

    for (unsigned i = 0; i < 30u; ++i) {
        TEST_ASSERT_EQUAL_INT(LISA_AUDIO_COMPLETION_PUBLISH,
                              stream_complete(&record, true,
                                              (uint64_t)i * 16000u));
    }
    TEST_ASSERT_EQUAL_INT(30, lisa_audio_buffer_count_state(
                                  &record.owner, LISA_AUDIO_BUFFER_READY));
    TEST_ASSERT_EQUAL_INT(2, lisa_audio_buffer_count_state(
                                 &record.owner, LISA_AUDIO_BUFFER_DMA));
    TEST_ASSERT_EQUAL_INT(0, lisa_audio_buffer_count_state(
                                 &record.owner, LISA_AUDIO_BUFFER_FREE));
    TEST_ASSERT_EQUAL_INT(LISA_AUDIO_COMPLETION_REUSE_CURRENT,
                          stream_complete(&record, true, 480000u));
}

void test_completion_rejects_ambiguous_dual_done(void)
{
    stream_model_t record;
    stream_start(&record, 0x18000u);

    uint8_t before[POOL_COUNT];
    memcpy(before, record.states, sizeof(before));
    void *completed = find_state(&record, LISA_AUDIO_BUFFER_DMA);

    lisa_audio_completion_result_t result = lisa_audio_prepare_completion(
        &record.owner, completed, NULL, true, true);

    TEST_ASSERT_EQUAL_INT(LISA_AUDIO_COMPLETION_RECOVER, result.action);
    TEST_ASSERT_NULL(result.reload_buffer);
    TEST_ASSERT_NULL(result.return_to_free);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(before, record.states, POOL_COUNT);
    TEST_ASSERT_EQUAL_UINT(30u, record.free_count);
    assert_invariant(&record);
}

void test_completion_rolls_replacement_back_on_invalid_completed_buffer(void)
{
    stream_model_t record;
    stream_start(&record, 0x1a000u);

    void *replacement = free_pop(&record);
    TEST_ASSERT_NOT_NULL(replacement);
    lisa_audio_completion_result_t result = lisa_audio_prepare_completion(
        &record.owner, (void *)(uintptr_t)0xdead0000u, replacement,
        true, false);

    TEST_ASSERT_EQUAL_INT(LISA_AUDIO_COMPLETION_RECOVER, result.action);
    TEST_ASSERT_NULL(result.reload_buffer);
    TEST_ASSERT_EQUAL_PTR(replacement, result.return_to_free);
    TEST_ASSERT_EQUAL_INT(LISA_AUDIO_BUFFER_FREE,
                          record.states[lisa_audio_buffer_index(
                              &record.owner, replacement)]);
    free_push(&record, result.return_to_free);
    assert_invariant(&record);
}

void test_completion_returns_unused_replacement_for_invalid_frame(void)
{
    stream_model_t record;
    stream_start(&record, 0x1b000u);

    void *completed = find_state(&record, LISA_AUDIO_BUFFER_DMA);
    void *replacement = free_pop(&record);
    TEST_ASSERT_NOT_NULL(replacement);
    lisa_audio_completion_result_t result = lisa_audio_prepare_completion(
        &record.owner, completed, replacement, false, false);

    TEST_ASSERT_EQUAL_INT(LISA_AUDIO_COMPLETION_REUSE_CURRENT, result.action);
    TEST_ASSERT_EQUAL_PTR(completed, result.reload_buffer);
    TEST_ASSERT_EQUAL_PTR(replacement, result.return_to_free);
    free_push(&record, result.return_to_free);
    assert_invariant(&record);
}

void test_tx_dual_done_requires_recovery_before_buffer_handoff(void)
{
    TEST_ASSERT_EQUAL_INT(
        LISA_AUDIO_TX_COMPLETION_NONE,
        lisa_audio_tx_completion_action(false, false));
    TEST_ASSERT_EQUAL_INT(
        LISA_AUDIO_TX_COMPLETION_ADVANCE,
        lisa_audio_tx_completion_action(true, false));
    TEST_ASSERT_EQUAL_INT(
        LISA_AUDIO_TX_COMPLETION_ADVANCE,
        lisa_audio_tx_completion_action(false, true));
    TEST_ASSERT_EQUAL_INT(
        LISA_AUDIO_TX_COMPLETION_RECOVER,
        lisa_audio_tx_completion_action(true, true));
}

void test_completion_quarantines_reload_failure_until_abort_retry(void)
{
    stream_model_t record;
    stream_start(&record, 0x1c000u);

    void *completed = find_state(&record, LISA_AUDIO_BUFFER_DMA);
    void *replacement = free_pop(&record);
    TEST_ASSERT_NOT_NULL(replacement);
    lisa_audio_completion_result_t result = lisa_audio_prepare_completion(
        &record.owner, completed, replacement, true, false);

    TEST_ASSERT_EQUAL_INT(LISA_AUDIO_COMPLETION_PUBLISH, result.action);
    TEST_ASSERT_EQUAL_PTR(replacement, result.reload_buffer);
    TEST_ASSERT_EQUAL_INT(LISA_AUDIO_BUFFER_READY,
                          record.states[lisa_audio_buffer_index(
                              &record.owner, completed)]);
    TEST_ASSERT_EQUAL_INT(LISA_AUDIO_BUFFER_DMA,
                          record.states[lisa_audio_buffer_index(
                              &record.owner, replacement)]);
    ready_push(&record, completed, 16000u);
    assert_invariant(&record);

    TEST_ASSERT_TRUE(lisa_audio_reload_requires_recovery(false));
    recover_after_reload_failure(&record, false);
    TEST_ASSERT_EQUAL_UINT(1u, record.ready_count);
    TEST_ASSERT_EQUAL_INT(2, lisa_audio_buffer_count_state(
                                 &record.owner, LISA_AUDIO_BUFFER_DMA));

    recover_after_reload_failure(&record, true);
    TEST_ASSERT_EQUAL_UINT(0u, record.ready_count);
    TEST_ASSERT_EQUAL_UINT(30u, record.free_count);
    TEST_ASSERT_EQUAL_INT(2, lisa_audio_buffer_count_state(
                                 &record.owner, LISA_AUDIO_BUFFER_DMA));
}

void test_pool_preserves_ownership_during_pairing_and_recovery(void)
{
    stream_model_t record;
    stream_model_t echo;
    stream_start(&record, 0x20000u);
    stream_start(&echo, 0x40000u);

    (void)stream_complete(&record, true, 115083u);
    (void)stream_complete(&echo, true, 100000u);
    dispatch_once(&record, &echo, true);
    TEST_ASSERT_EQUAL_UINT(1u, record.ready_count);
    TEST_ASSERT_EQUAL_UINT(0u, echo.ready_count);
    (void)stream_complete(&echo, true, 116000u);
    dispatch_once(&record, &echo, true);
    TEST_ASSERT_EQUAL_UINT(0u, record.ready_count);
    TEST_ASSERT_EQUAL_UINT(0u, echo.ready_count);

    (void)stream_complete(&record, true, 132000u);
    recover_after_reload_failure(&record, false);
    TEST_ASSERT_EQUAL_INT(2, lisa_audio_buffer_count_state(
                                 &record.owner, LISA_AUDIO_BUFFER_DMA));
    recover_after_reload_failure(&record, true);
}

void test_fifo_pairing_waits_for_both_queues(void)
{
    stream_model_t record;
    stream_model_t echo;

    stream_start(&record, 0x50000u);
    stream_start(&echo, 0x70000u);

    (void)stream_complete(&record, true, 100000u);
    dispatch_once(&record, &echo, false);
    TEST_ASSERT_EQUAL_UINT(1u, record.ready_count);
    TEST_ASSERT_EQUAL_UINT(0u, echo.ready_count);

    (void)stream_complete(&echo, true, 132000u);
    dispatch_once(&record, &echo, false);
    TEST_ASSERT_EQUAL_UINT(0u, record.ready_count);
    TEST_ASSERT_EQUAL_UINT(0u, echo.ready_count);
}

static uint32_t random_state;

static uint32_t next_random(void)
{
    random_state ^= random_state << 13;
    random_state ^= random_state >> 17;
    random_state ^= random_state << 5;
    return random_state;
}

void test_pool_preserves_ownership_under_random_load(void)
{
    stream_model_t record;
    stream_model_t echo;
    uint64_t record_timestamp = 200000u;
    uint64_t echo_timestamp = 200500u;

    stream_start(&record, 0x60000u);
    stream_start(&echo, 0x80000u);
    random_state = 0x5a17c9e3u;

    for (unsigned step = 0; step < 10000u; ++step) {
        uint32_t choice = next_random();
        stream_model_t *stream = (choice & 1u) ? &record : &echo;
        uint64_t *timestamp = (choice & 1u) ? &record_timestamp : &echo_timestamp;
        (void)stream_complete(stream, (choice % 37u) != 0u, *timestamp);
        *timestamp += 16000u;

        if ((choice % 97u) == 0u) {
            recover_after_reload_failure(stream, false);
            recover_after_reload_failure(stream, true);
        }
        if ((choice & 3u) != 0u) {
            dispatch_once(&record, &echo, true);
        }
        assert_invariant(&record);
        assert_invariant(&echo);
    }
}
