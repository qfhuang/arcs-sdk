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

#define PLAY_POOL_COUNT 32u

typedef struct {
    void *buffers[PLAY_POOL_COUNT];
    uint8_t states[PLAY_POOL_COUNT];
    lisa_audio_buffer_owner_t owner;
    void *free[PLAY_POOL_COUNT];
    size_t free_count;
    void *ready[PLAY_POOL_COUNT];
    size_t ready_count;
    bool idle;
    bool producer_blocked;
    bool recovery_pending;
    unsigned recovery_wakeups;
    void *ping_addr;
    void *pong_addr;
} play_recovery_model_t;

static void model_push(void **queue, size_t *count, void *buffer)
{
    TEST_ASSERT_LESS_THAN_UINT(PLAY_POOL_COUNT, *count);
    queue[(*count)++] = buffer;
}

static void *model_pop(void **queue, size_t *count)
{
    if (*count == 0u) {
        return NULL;
    }

    void *buffer = queue[0];
    memmove(&queue[0], &queue[1], (*count - 1u) * sizeof(queue[0]));
    --(*count);
    return buffer;
}

static void model_init(play_recovery_model_t *model)
{
    memset(model, 0, sizeof(*model));
    for (uintptr_t i = 0; i < PLAY_POOL_COUNT; ++i) {
        model->buffers[i] = (void *)(0x10000u + i * 0x200u);
    }
    TEST_ASSERT_TRUE(lisa_audio_buffer_owner_init(
        &model->owner, model->buffers, model->states, PLAY_POOL_COUNT));
    for (size_t i = 0; i < PLAY_POOL_COUNT; ++i) {
        model_push(model->free, &model->free_count, model->buffers[i]);
    }
    model->idle = true;
}

static unsigned model_queue_occurrences(const play_recovery_model_t *model,
                                        void *buffer)
{
    unsigned occurrences = 0;
    for (size_t i = 0; i < model->free_count; ++i) {
        occurrences += model->free[i] == buffer;
    }
    for (size_t i = 0; i < model->ready_count; ++i) {
        occurrences += model->ready[i] == buffer;
    }
    return occurrences;
}

static void model_assert_invariant(const play_recovery_model_t *model)
{
    unsigned free_count = lisa_audio_buffer_count_state(
        &model->owner, LISA_AUDIO_BUFFER_FREE);
    unsigned ready_count = lisa_audio_buffer_count_state(
        &model->owner, LISA_AUDIO_BUFFER_READY);
    unsigned dma_count = lisa_audio_buffer_count_state(
        &model->owner, LISA_AUDIO_BUFFER_DMA);
    unsigned borrowed_count = lisa_audio_buffer_count_state(
        &model->owner, LISA_AUDIO_BUFFER_BORROWED);

    TEST_ASSERT_EQUAL_UINT(PLAY_POOL_COUNT,
                           free_count + ready_count + dma_count + borrowed_count);
    TEST_ASSERT_EQUAL_UINT(model->free_count, free_count);
    TEST_ASSERT_EQUAL_UINT(model->ready_count, ready_count);

    for (size_t i = 0; i < PLAY_POOL_COUNT; ++i) {
        unsigned expected = (model->states[i] == LISA_AUDIO_BUFFER_FREE ||
                             model->states[i] == LISA_AUDIO_BUFFER_READY)
                                ? 1u
                                : 0u;
        TEST_ASSERT_EQUAL_UINT(expected,
                               model_queue_occurrences(model, model->buffers[i]));
    }
}

static bool model_rebuild(play_recovery_model_t *model)
{
    if (!model->idle || model->ping_addr != NULL || model->pong_addr != NULL ||
        lisa_audio_buffer_count_state(
            &model->owner, LISA_AUDIO_BUFFER_BORROWED) != 0u) {
        return false;
    }

    model->free_count = 0;
    model->ready_count = 0;
    if (!lisa_audio_buffer_owner_init(&model->owner, model->buffers,
                                      model->states, PLAY_POOL_COUNT)) {
        return false;
    }
    for (size_t i = 0; i < PLAY_POOL_COUNT; ++i) {
        model_push(model->free, &model->free_count, model->buffers[i]);
    }
    return true;
}

static bool model_send_ready_interruptible(play_recovery_model_t *model,
                                           void *buffer)
{
    while (!model->producer_blocked) {
        if (model->ready_count < PLAY_POOL_COUNT) {
            model_push(model->ready, &model->ready_count, buffer);
            return true;
        }
        model->producer_blocked = true;
    }
    return false;
}

static void model_get_buffer_transition_failure(
    play_recovery_model_t *model)
{
    void *buffer = model_pop(model->free, &model->free_count);
    TEST_ASSERT_NOT_NULL(buffer);
    int index = lisa_audio_buffer_index(&model->owner, buffer);
    TEST_ASSERT_GREATER_OR_EQUAL_INT(0, index);
    model->states[index] = LISA_AUDIO_BUFFER_READY;
    if (!lisa_audio_buffer_transition(
            &model->owner, buffer, LISA_AUDIO_BUFFER_FREE,
            LISA_AUDIO_BUFFER_BORROWED)) {
        model->recovery_pending = true;
    }
    if (model->recovery_pending) {
        ++model->recovery_wakeups;
    }
}

void test_play_recovery_rebuilds_pool_after_transition_failure(void)
{
    play_recovery_model_t model;
    model_init(&model);

    void *lost = model_pop(model.free, &model.free_count);
    TEST_ASSERT_NOT_NULL(lost);
    int index = lisa_audio_buffer_index(&model.owner, lost);
    TEST_ASSERT_GREATER_OR_EQUAL_INT(0, index);
    model.states[index] = LISA_AUDIO_BUFFER_READY;
    TEST_ASSERT_FALSE(lisa_audio_buffer_transition(
        &model.owner, lost, LISA_AUDIO_BUFFER_FREE, LISA_AUDIO_BUFFER_DMA));

    TEST_ASSERT_TRUE(model_rebuild(&model));
    model_assert_invariant(&model);
}

void test_play_recovery_rebuilds_pool_after_free_send_failure(void)
{
    play_recovery_model_t model;
    model_init(&model);

    void *lost = model_pop(model.free, &model.free_count);
    TEST_ASSERT_TRUE(lisa_audio_buffer_transition(
        &model.owner, lost, LISA_AUDIO_BUFFER_FREE, LISA_AUDIO_BUFFER_DMA));
    TEST_ASSERT_TRUE(lisa_audio_buffer_transition(
        &model.owner, lost, LISA_AUDIO_BUFFER_DMA, LISA_AUDIO_BUFFER_FREE));
    /* Inject a failed FREE queue send by deliberately leaving lost unqueued. */

    TEST_ASSERT_TRUE(model_rebuild(&model));
    model_assert_invariant(&model);
}

void test_play_recovery_rebuilds_pool_after_ready_start_failure(void)
{
    play_recovery_model_t model;
    model_init(&model);

    void *lost = model_pop(model.free, &model.free_count);
    TEST_ASSERT_TRUE(lisa_audio_buffer_transition(
        &model.owner, lost, LISA_AUDIO_BUFFER_FREE, LISA_AUDIO_BUFFER_READY));
    model_push(model.ready, &model.ready_count, lost);
    TEST_ASSERT_EQUAL_PTR(lost, model_pop(model.ready, &model.ready_count));
    int index = lisa_audio_buffer_index(&model.owner, lost);
    TEST_ASSERT_GREATER_OR_EQUAL_INT(0, index);
    model.states[index] = LISA_AUDIO_BUFFER_FREE;
    TEST_ASSERT_FALSE(lisa_audio_buffer_transition(
        &model.owner, lost, LISA_AUDIO_BUFFER_READY, LISA_AUDIO_BUFFER_DMA));

    TEST_ASSERT_TRUE(model_rebuild(&model));
    model_assert_invariant(&model);
}

void test_play_recovery_waits_for_outstanding_borrow(void)
{
    play_recovery_model_t model;
    model_init(&model);

    void *borrowed = model_pop(model.free, &model.free_count);
    TEST_ASSERT_TRUE(lisa_audio_buffer_transition(
        &model.owner, borrowed, LISA_AUDIO_BUFFER_FREE,
        LISA_AUDIO_BUFFER_BORROWED));

    TEST_ASSERT_FALSE(model_rebuild(&model));
    TEST_ASSERT_EQUAL_INT(
        LISA_AUDIO_BUFFER_BORROWED,
        model.states[lisa_audio_buffer_index(&model.owner, borrowed)]);
    TEST_ASSERT_EQUAL_UINT(0u, model_queue_occurrences(&model, borrowed));

    TEST_ASSERT_TRUE(lisa_audio_buffer_transition(
        &model.owner, borrowed, LISA_AUDIO_BUFFER_BORROWED,
        LISA_AUDIO_BUFFER_FREE));
    model_push(model.free, &model.free_count, borrowed);
    TEST_ASSERT_TRUE(model_rebuild(&model));
    model_assert_invariant(&model);
}

void test_play_ready_send_stops_when_recovery_blocks_producer(void)
{
    play_recovery_model_t model;
    model_init(&model);

    while (model.ready_count < PLAY_POOL_COUNT) {
        model.ready[model.ready_count++] = (void *)(uintptr_t)0xdead0000u;
    }
    void *buffer = model_pop(model.free, &model.free_count);
    TEST_ASSERT_TRUE(lisa_audio_buffer_transition(
        &model.owner, buffer, LISA_AUDIO_BUFFER_FREE,
        LISA_AUDIO_BUFFER_READY));

    TEST_ASSERT_FALSE(model_send_ready_interruptible(&model, buffer));
    TEST_ASSERT_TRUE(model.producer_blocked);
    TEST_ASSERT_TRUE(lisa_audio_buffer_transition(
        &model.owner, buffer, LISA_AUDIO_BUFFER_READY,
        LISA_AUDIO_BUFFER_FREE));
    model.free[model.free_count++] = buffer;

    model.ready_count = 0;
    model_assert_invariant(&model);
}

void test_get_buffer_transition_failure_wakes_recovery(void)
{
    play_recovery_model_t model;
    model_init(&model);

    model_get_buffer_transition_failure(&model);

    TEST_ASSERT_TRUE(model.recovery_pending);
    TEST_ASSERT_EQUAL_UINT(1u, model.recovery_wakeups);
}
