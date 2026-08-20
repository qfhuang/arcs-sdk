/*
 * Copyright (c) 2026, LISTENAI
 * SPDX-License-Identifier: Apache-2.0
 */

#include "unity.h"

#include <stdint.h>

#include "lisa_audio_buffer_owner.h"
#include "lisa_audio_ownership_diag.h"

void test_ownership_diag_captures_first_failure_context(void)
{
    void *buffers[] = {
        (void *)(uintptr_t)0x1000,
        (void *)(uintptr_t)0x1200,
    };
    uint8_t states[2];
    lisa_audio_buffer_owner_t owner;
    lisa_audio_ownership_diag_t diag = {0};

    TEST_ASSERT_TRUE(lisa_audio_buffer_owner_init(
        &owner, buffers, states, 2));
    TEST_ASSERT_TRUE(lisa_audio_buffer_transition(
        &owner, buffers[0], LISA_AUDIO_BUFFER_FREE,
        LISA_AUDIO_BUFFER_DMA));

    TEST_ASSERT_TRUE(lisa_audio_ownership_diag_capture(
        &diag, LISA_AUDIO_OWNERSHIP_COMPLETED_NOT_DMA,
        &owner, buffers[0], buffers[1], 0x18u, 7u, 23u));
    TEST_ASSERT_EQUAL_UINT32(LISA_AUDIO_OWNERSHIP_COMPLETED_NOT_DMA,
                             lisa_audio_ownership_diag_site(&diag));
    TEST_ASSERT_EQUAL_HEX32(0x1000u, diag.completed_addr);
    TEST_ASSERT_EQUAL_HEX32(0x1200u, diag.replacement_addr);
    TEST_ASSERT_EQUAL_UINT8(LISA_AUDIO_BUFFER_DMA, diag.completed_state);
    TEST_ASSERT_EQUAL_UINT8(LISA_AUDIO_BUFFER_FREE, diag.replacement_state);
    TEST_ASSERT_EQUAL_HEX32(0x18u, diag.dma_event);
    TEST_ASSERT_EQUAL_UINT8(7u, diag.ready_depth);
    TEST_ASSERT_EQUAL_UINT8(23u, diag.free_depth);

    TEST_ASSERT_FALSE(lisa_audio_ownership_diag_capture(
        &diag, LISA_AUDIO_OWNERSHIP_FREE_QUEUE_RETURN,
        &owner, buffers[1], NULL, 0x08u, 8u, 22u));
    TEST_ASSERT_EQUAL_UINT32(LISA_AUDIO_OWNERSHIP_COMPLETED_NOT_DMA,
                             lisa_audio_ownership_diag_site(&diag));
    TEST_ASSERT_EQUAL_HEX32(0x1000u, diag.completed_addr);
}

void test_ownership_diag_marks_unknown_addresses_and_can_be_rearmed(void)
{
    void *buffers[] = {(void *)(uintptr_t)0x2000};
    uint8_t states[1];
    lisa_audio_buffer_owner_t owner;
    lisa_audio_ownership_diag_t diag = {0};

    TEST_ASSERT_TRUE(lisa_audio_buffer_owner_init(
        &owner, buffers, states, 1));
    TEST_ASSERT_TRUE(lisa_audio_ownership_diag_capture(
        &diag, LISA_AUDIO_OWNERSHIP_COMPLETED_OUTSIDE_POOL,
        &owner, (void *)(uintptr_t)0xdead0000u, NULL, 0x10u, 0u, 1u));
    TEST_ASSERT_EQUAL_UINT8(LISA_AUDIO_BUFFER_STATE_UNKNOWN,
                            diag.completed_state);
    TEST_ASSERT_EQUAL_UINT8(LISA_AUDIO_BUFFER_STATE_UNKNOWN,
                            diag.replacement_state);

    lisa_audio_ownership_diag_clear(&diag);
    TEST_ASSERT_EQUAL_UINT32(LISA_AUDIO_OWNERSHIP_NONE,
                             lisa_audio_ownership_diag_site(&diag));
    TEST_ASSERT_TRUE(lisa_audio_ownership_diag_capture(
        &diag, LISA_AUDIO_OWNERSHIP_FREE_QUEUE_RETURN,
        &owner, buffers[0], NULL, 0u, 1u, 0u));
    TEST_ASSERT_EQUAL_UINT32(LISA_AUDIO_OWNERSHIP_FREE_QUEUE_RETURN,
                             lisa_audio_ownership_diag_site(&diag));
}
