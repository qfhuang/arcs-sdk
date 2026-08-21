/*
 * Copyright (c) 2026, LISTENAI
 * SPDX-License-Identifier: Apache-2.0
 */

#include "unity.h"

#include "lisa_audio_pairing.h"

void test_timestamp_sync_mode_drops_misaligned_heads(void)
{
    TEST_ASSERT_EQUAL_INT(
        LISA_AUDIO_PAIR_DROP_RECORD,
        lisa_audio_pair_action_for_mode(true, 100000u, 116000u, 16000u));
    TEST_ASSERT_EQUAL_INT(
        LISA_AUDIO_PAIR_DROP_ECHO,
        lisa_audio_pair_action_for_mode(true, 116000u, 100000u, 16000u));
}

void test_fifo_mode_pairs_heads_without_timestamp_filtering(void)
{
    TEST_ASSERT_EQUAL_INT(
        LISA_AUDIO_PAIR_READY,
        lisa_audio_pair_action_for_mode(false, 100000u, 132000u, 16000u));
    TEST_ASSERT_EQUAL_INT(
        LISA_AUDIO_PAIR_READY,
        lisa_audio_pair_action_for_mode(false, 132000u, 100000u, 16000u));
}

void test_timestamp_distance_handles_both_orders(void)
{
    TEST_ASSERT_EQUAL_UINT64(
        32000u, lisa_audio_timestamp_distance_us(100000u, 132000u));
    TEST_ASSERT_EQUAL_UINT64(
        32000u, lisa_audio_timestamp_distance_us(132000u, 100000u));
}

void test_pair_wait_requests_recovery_after_one_side_stalls(void)
{
    lisa_audio_pair_wait_tracker_t tracker = {0};

    TEST_ASSERT_EQUAL_INT(
        LISA_AUDIO_PAIR_WAIT,
        lisa_audio_pair_wait_update(&tracker, true, false, 1000u, 64u));
    TEST_ASSERT_EQUAL_INT(
        LISA_AUDIO_PAIR_WAIT,
        lisa_audio_pair_wait_update(&tracker, true, false, 1063u, 64u));
    TEST_ASSERT_EQUAL_INT(
        LISA_AUDIO_PAIR_WAIT_RECOVER,
        lisa_audio_pair_wait_update(&tracker, true, false, 1064u, 64u));
}

void test_pair_wait_requests_recovery_when_both_sides_stop(void)
{
    lisa_audio_pair_wait_tracker_t tracker = {0};

    TEST_ASSERT_EQUAL_INT(
        LISA_AUDIO_PAIR_WAIT,
        lisa_audio_pair_wait_update(&tracker, false, false, 2000u, 64u));
    TEST_ASSERT_EQUAL_INT(
        LISA_AUDIO_PAIR_WAIT_RECOVER,
        lisa_audio_pair_wait_update(&tracker, false, false, 2064u, 64u));
}

void test_pair_wait_resets_when_both_streams_make_progress(void)
{
    lisa_audio_pair_wait_tracker_t tracker = {0};

    TEST_ASSERT_EQUAL_INT(
        LISA_AUDIO_PAIR_WAIT,
        lisa_audio_pair_wait_update(&tracker, true, false, 1000u, 64u));
    TEST_ASSERT_EQUAL_INT(
        LISA_AUDIO_PAIR_WAIT_NONE,
        lisa_audio_pair_wait_update(&tracker, true, true, 1032u, 64u));
    TEST_ASSERT_EQUAL_INT(
        LISA_AUDIO_PAIR_WAIT,
        lisa_audio_pair_wait_update(&tracker, true, false, 1100u, 64u));
    TEST_ASSERT_EQUAL_INT(
        LISA_AUDIO_PAIR_WAIT,
        lisa_audio_pair_wait_update(&tracker, true, false, 1163u, 64u));
}

void test_pair_wait_timeout_handles_tick_wrap(void)
{
    lisa_audio_pair_wait_tracker_t tracker = {0};

    TEST_ASSERT_EQUAL_INT(
        LISA_AUDIO_PAIR_WAIT,
        lisa_audio_pair_wait_update(&tracker, true, false, UINT32_MAX - 31u,
                                    64u));
    TEST_ASSERT_EQUAL_INT(
        LISA_AUDIO_PAIR_WAIT_RECOVER,
        lisa_audio_pair_wait_update(&tracker, true, false, 32u, 64u));
}
