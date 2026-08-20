/*
 * Copyright (c) 2026, LISTENAI
 * SPDX-License-Identifier: Apache-2.0
 */

#include "unity.h"

#include <stdint.h>

#include "lisa_audio_buffer_owner.h"

void test_owner_rejects_duplicate_addresses_and_illegal_transitions(void)
{
    void *buffers[] = {
        (void *)(uintptr_t)0x1000,
        (void *)(uintptr_t)0x1200,
        (void *)(uintptr_t)0x1400,
    };
    uint8_t states[3];
    lisa_audio_buffer_owner_t owner;

    TEST_ASSERT_TRUE(lisa_audio_buffer_owner_init(&owner, buffers, states, 3));
    TEST_ASSERT_EQUAL_INT(3, lisa_audio_buffer_count_state(
                                 &owner, LISA_AUDIO_BUFFER_FREE));
    TEST_ASSERT_TRUE(lisa_audio_buffer_transition(
        &owner, buffers[0], LISA_AUDIO_BUFFER_FREE, LISA_AUDIO_BUFFER_DMA));
    TEST_ASSERT_FALSE(lisa_audio_buffer_transition(
        &owner, buffers[0], LISA_AUDIO_BUFFER_FREE, LISA_AUDIO_BUFFER_DMA));
    TEST_ASSERT_FALSE(lisa_audio_buffer_transition(
        &owner, buffers[0], LISA_AUDIO_BUFFER_DMA,
        LISA_AUDIO_BUFFER_READING));
    TEST_ASSERT_TRUE(lisa_audio_buffer_transition(
        &owner, buffers[0], LISA_AUDIO_BUFFER_DMA, LISA_AUDIO_BUFFER_READY));
    TEST_ASSERT_TRUE(lisa_audio_buffer_transition(
        &owner, buffers[0], LISA_AUDIO_BUFFER_READY,
        LISA_AUDIO_BUFFER_READING));
    TEST_ASSERT_TRUE(lisa_audio_buffer_transition(
        &owner, buffers[0], LISA_AUDIO_BUFFER_READING,
        LISA_AUDIO_BUFFER_FREE));
    TEST_ASSERT_FALSE(lisa_audio_buffer_transition(
        &owner, (void *)(uintptr_t)0x9999, LISA_AUDIO_BUFFER_FREE,
        LISA_AUDIO_BUFFER_DMA));

    void *duplicates[] = {buffers[0], buffers[0], buffers[2]};
    TEST_ASSERT_FALSE(lisa_audio_buffer_owner_init(
        &owner, duplicates, states, 3));
    TEST_ASSERT_NULL(owner.buffers);
    TEST_ASSERT_EQUAL_INT(0, owner.count);
}

void test_owner_tracks_borrow_commit_and_return(void)
{
    void *buffers[] = {
        (void *)(uintptr_t)0x8000,
        (void *)(uintptr_t)0x8200,
    };
    uint8_t states[2];
    lisa_audio_buffer_owner_t owner;

    TEST_ASSERT_TRUE(lisa_audio_buffer_owner_init(&owner, buffers, states, 2));
    TEST_ASSERT_TRUE(lisa_audio_buffer_transition(
        &owner, buffers[0], LISA_AUDIO_BUFFER_FREE,
        LISA_AUDIO_BUFFER_BORROWED));
    TEST_ASSERT_FALSE(lisa_audio_buffer_transition(
        &owner, buffers[0], LISA_AUDIO_BUFFER_BORROWED,
        LISA_AUDIO_BUFFER_DMA));
    TEST_ASSERT_TRUE(lisa_audio_buffer_transition(
        &owner, buffers[0], LISA_AUDIO_BUFFER_BORROWED,
        LISA_AUDIO_BUFFER_READY));
    TEST_ASSERT_TRUE(lisa_audio_buffer_transition(
        &owner, buffers[0], LISA_AUDIO_BUFFER_READY, LISA_AUDIO_BUFFER_DMA));
    TEST_ASSERT_TRUE(lisa_audio_buffer_transition(
        &owner, buffers[0], LISA_AUDIO_BUFFER_DMA, LISA_AUDIO_BUFFER_FREE));

    TEST_ASSERT_TRUE(lisa_audio_buffer_transition(
        &owner, buffers[1], LISA_AUDIO_BUFFER_FREE,
        LISA_AUDIO_BUFFER_BORROWED));
    TEST_ASSERT_TRUE(lisa_audio_buffer_transition(
        &owner, buffers[1], LISA_AUDIO_BUFFER_BORROWED,
        LISA_AUDIO_BUFFER_FREE));
    TEST_ASSERT_EQUAL_INT(2, lisa_audio_buffer_count_state(
                                 &owner, LISA_AUDIO_BUFFER_FREE));
}
