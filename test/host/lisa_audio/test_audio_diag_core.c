/*
 * Copyright (c) 2026, LISTENAI
 * SPDX-License-Identifier: Apache-2.0
 */

#include "unity.h"

#include <stdint.h>

#include "lisa_audio_diag_core.h"

static lisa_audio_diag_entry_t record_storage[LISA_AUDIO_DIAG_TRACE_CAPACITY];
static lisa_audio_diag_entry_t echo_storage[LISA_AUDIO_DIAG_TRACE_CAPACITY];
static lisa_audio_diag_entry_t snapshot[LISA_AUDIO_DIAG_TRACE_CAPACITY];

static lisa_audio_diag_token_t begin_event(lisa_audio_diag_core_t *core,
                                           lisa_audio_diag_stream_t stream,
                                           uint64_t timestamp)
{
    return lisa_audio_diag_begin(core, stream, timestamp, 0x55u,
                                 0x1000u + (uint32_t)stream, 256u, 0u);
}

void test_diag_entry_and_trace_behavior(void)
{
    _Static_assert(sizeof(lisa_audio_diag_entry_t) == 32u,
                   "flight recorder entry must be 32 bytes");
    _Static_assert(2u * LISA_AUDIO_DIAG_TRACE_CAPACITY *
                           sizeof(lisa_audio_diag_entry_t) ==
                       16384u,
                   "record and echo traces must total 16 KiB");

    lisa_audio_diag_core_t core;
    lisa_audio_diag_core_init(&core, record_storage, echo_storage);
    TEST_ASSERT_EQUAL_INT(LISA_AUDIO_DIAG_STATE_ARMED, core.state);

    lisa_audio_diag_token_t first = begin_event(
        &core, LISA_AUDIO_DIAG_STREAM_RECORD, 1000u);
    lisa_audio_diag_token_t second = begin_event(
        &core, LISA_AUDIO_DIAG_STREAM_RECORD, 17000u);
    TEST_ASSERT_EQUAL_UINT32(1u, first.sequence);
    TEST_ASSERT_EQUAL_UINT32(2u, second.sequence);
    TEST_ASSERT_EQUAL_UINT32(16000u, core.stream[0].interval_min_us);

    lisa_audio_diag_update_transfer(
        &core, second, 0x2000u, 128u, LISA_AUDIO_DIAG_FLAG_SHORT_BLOCK);
    lisa_audio_diag_update_submit(
        &core, second, 7u, LISA_AUDIO_DIAG_FLAG_QUEUE_FULL);
    lisa_audio_diag_update_event_bits(
        &core, second, LISA_AUDIO_DIAG_EVENT_FREE_EXHAUSTION |
                           LISA_AUDIO_DIAG_EVENT_OWNERSHIP_INVALID);
    TEST_ASSERT_EQUAL_HEX32(0x2000u, record_storage[second.slot].reported_addr);
    TEST_ASSERT_EQUAL_UINT16(128u, record_storage[second.slot].samples);
    TEST_ASSERT_EQUAL_UINT8(7u, record_storage[second.slot].queue_depth);
    TEST_ASSERT_BITS_HIGH(LISA_AUDIO_DIAG_EVENT_FREE_EXHAUSTION |
                              LISA_AUDIO_DIAG_EVENT_OWNERSHIP_INVALID,
                          record_storage[second.slot].event_bits);

    lisa_audio_diag_clear(&core);
    for (uint32_t i = 0; i < 300u; ++i) {
        (void)begin_event(&core, LISA_AUDIO_DIAG_STREAM_RECORD,
                          (uint64_t)i * 16000u);
    }
    size_t count = lisa_audio_diag_snapshot(
        &core, LISA_AUDIO_DIAG_STREAM_RECORD, snapshot,
        LISA_AUDIO_DIAG_TRACE_CAPACITY);
    TEST_ASSERT_EQUAL_UINT(LISA_AUDIO_DIAG_TRACE_CAPACITY, count);
    TEST_ASSERT_EQUAL_UINT32(45u, snapshot[0].sequence);
    TEST_ASSERT_EQUAL_UINT32(300u, snapshot[count - 1u].sequence);

    lisa_audio_diag_token_t trigger = begin_event(
        &core, LISA_AUDIO_DIAG_STREAM_ECHO, 1000000u);
    TEST_ASSERT_TRUE(lisa_audio_diag_trigger(
        &core, LISA_AUDIO_DIAG_TRIGGER_QUEUE_FULL, trigger, 1u));
    TEST_ASSERT_FALSE(lisa_audio_diag_trigger(
        &core, LISA_AUDIO_DIAG_TRIGGER_RELOAD_FAILURE, trigger, 1u));
    lisa_audio_diag_complete(&core, trigger);
    lisa_audio_diag_token_t post = begin_event(
        &core, LISA_AUDIO_DIAG_STREAM_RECORD, 5000000u);
    lisa_audio_diag_complete(&core, post);
    TEST_ASSERT_EQUAL_INT(LISA_AUDIO_DIAG_STATE_FROZEN, core.state);
}
