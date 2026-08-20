/*
 * Copyright (c) 2026, LISTENAI
 * SPDX-License-Identifier: Apache-2.0
 */

#include "unity.h"

void test_owner_rejects_duplicate_addresses_and_illegal_transitions(void);
void test_owner_tracks_borrow_commit_and_return(void);
void test_ownership_diag_captures_first_failure_context(void);
void test_ownership_diag_marks_unknown_addresses_and_can_be_rearmed(void);
void test_pool_reuses_current_dma_buffer_when_free_is_empty(void);
void test_completion_rejects_ambiguous_dual_done(void);
void test_completion_rolls_replacement_back_on_invalid_completed_buffer(void);
void test_completion_returns_unused_replacement_for_invalid_frame(void);
void test_tx_dual_done_requires_recovery_before_buffer_handoff(void);
void test_completion_quarantines_reload_failure_until_abort_retry(void);
void test_pool_preserves_ownership_during_pairing_and_recovery(void);
void test_pool_preserves_ownership_under_random_load(void);
void test_fifo_pairing_waits_for_both_queues(void);
void test_play_recovery_rebuilds_pool_after_transition_failure(void);
void test_play_recovery_rebuilds_pool_after_free_send_failure(void);
void test_play_recovery_rebuilds_pool_after_ready_start_failure(void);
void test_play_recovery_waits_for_outstanding_borrow(void);
void test_play_ready_send_stops_when_recovery_blocks_producer(void);
void test_get_buffer_transition_failure_wakes_recovery(void);
void test_diag_entry_and_trace_behavior(void);
void test_timestamp_sync_mode_drops_misaligned_heads(void);
void test_fifo_mode_pairs_heads_without_timestamp_filtering(void);
void test_timestamp_distance_handles_both_orders(void);
void test_pair_wait_requests_recovery_after_one_side_stalls(void);
void test_pair_wait_requests_recovery_when_both_sides_stop(void);
void test_pair_wait_resets_when_both_streams_make_progress(void);
void test_pair_wait_timeout_handles_tick_wrap(void);

void setUp(void)
{
}

void tearDown(void)
{
}

int main(void)
{
    UnityBegin("test/host/lisa_audio");
    RUN_TEST(test_owner_rejects_duplicate_addresses_and_illegal_transitions,
             __LINE__);
    RUN_TEST(test_owner_tracks_borrow_commit_and_return, __LINE__);
    RUN_TEST(test_ownership_diag_captures_first_failure_context, __LINE__);
    RUN_TEST(test_ownership_diag_marks_unknown_addresses_and_can_be_rearmed,
             __LINE__);
    RUN_TEST(test_pool_reuses_current_dma_buffer_when_free_is_empty, __LINE__);
    RUN_TEST(test_completion_rejects_ambiguous_dual_done, __LINE__);
    RUN_TEST(test_completion_rolls_replacement_back_on_invalid_completed_buffer,
             __LINE__);
    RUN_TEST(test_completion_returns_unused_replacement_for_invalid_frame,
             __LINE__);
    RUN_TEST(test_tx_dual_done_requires_recovery_before_buffer_handoff,
             __LINE__);
    RUN_TEST(test_completion_quarantines_reload_failure_until_abort_retry,
             __LINE__);
    RUN_TEST(test_pool_preserves_ownership_during_pairing_and_recovery,
             __LINE__);
    RUN_TEST(test_pool_preserves_ownership_under_random_load, __LINE__);
    RUN_TEST(test_fifo_pairing_waits_for_both_queues, __LINE__);
    RUN_TEST(test_play_recovery_rebuilds_pool_after_transition_failure,
             __LINE__);
    RUN_TEST(test_play_recovery_rebuilds_pool_after_free_send_failure,
             __LINE__);
    RUN_TEST(test_play_recovery_rebuilds_pool_after_ready_start_failure,
             __LINE__);
    RUN_TEST(test_play_recovery_waits_for_outstanding_borrow, __LINE__);
    RUN_TEST(test_play_ready_send_stops_when_recovery_blocks_producer,
             __LINE__);
    RUN_TEST(test_get_buffer_transition_failure_wakes_recovery, __LINE__);
    RUN_TEST(test_diag_entry_and_trace_behavior, __LINE__);
    RUN_TEST(test_timestamp_sync_mode_drops_misaligned_heads, __LINE__);
    RUN_TEST(test_fifo_mode_pairs_heads_without_timestamp_filtering, __LINE__);
    RUN_TEST(test_timestamp_distance_handles_both_orders, __LINE__);
    RUN_TEST(test_pair_wait_requests_recovery_after_one_side_stalls, __LINE__);
    RUN_TEST(test_pair_wait_requests_recovery_when_both_sides_stop, __LINE__);
    RUN_TEST(test_pair_wait_resets_when_both_streams_make_progress, __LINE__);
    RUN_TEST(test_pair_wait_timeout_handles_tick_wrap, __LINE__);
    return UnityEnd();
}
