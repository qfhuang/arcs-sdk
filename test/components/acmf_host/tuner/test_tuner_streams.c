#include <stdint.h>
#include <string.h>

#include "fake_acomp_tuner.h"
#include "lisa_audio.h"
#include "task.h"
#include "test_tuner_support.h"
#include "tuner/acomp_tuner.h"
#include "tunner_audio_play.h"
#include "unity.h"

static void fill_bytes(uint8_t *data, size_t length, uint8_t seed)
{
    for (size_t i = 0; i < length; ++i) {
        data[i] = (uint8_t)(seed + i * 17U);
    }
}

void test_tuner_direct_aligned_and_partial_writes_preserve_bytes(void)
{
    uint8_t first[512];
    uint8_t tail[512];
    fake_acomp_tuner_state_t tuner;

    fill_bytes(first, sizeof(first), 3U);
    fill_bytes(tail, sizeof(tail), 91U);
    TEST_ASSERT_EQUAL_INT(0, tunner_audio_direct_prepare(16000U));
    TEST_ASSERT_EQUAL_INT(512, tunner_audio_direct_write(first, sizeof(first),
                                                        16000U));
    TEST_ASSERT_TRUE(tuner_test_wait_for_acomp_calls(FAKE_ACOMP_OP_TX_SUBMIT,
                                                     1U, 200U));
    fake_acomp_tuner_get_state(&tuner);
    TEST_ASSERT_EQUAL_UINT32(sizeof(first), tuner.last_tx_length);
    TEST_ASSERT_EQUAL_MEMORY(first, tuner.last_tx_data, sizeof(first));

    TEST_ASSERT_EQUAL_INT(510, tunner_audio_direct_write(tail, 510U, 16000U));
    fake_acomp_tuner_get_state(&tuner);
    TEST_ASSERT_EQUAL_UINT(1U, tuner.call_count[FAKE_ACOMP_OP_TX_SUBMIT]);
    TEST_ASSERT_EQUAL_INT(2, tunner_audio_direct_write(&tail[510], 2U, 16000U));
    TEST_ASSERT_TRUE(tuner_test_wait_for_acomp_calls(FAKE_ACOMP_OP_TX_SUBMIT,
                                                     2U, 200U));
    fake_acomp_tuner_get_state(&tuner);
    TEST_ASSERT_EQUAL_UINT32(sizeof(tail), tuner.last_tx_length);
    TEST_ASSERT_EQUAL_MEMORY(tail, tuner.last_tx_data, sizeof(tail));
}

void test_tuner_queued_pcm_reaches_acomp_exactly(void)
{
    uint8_t pcm[1024];
    fake_acomp_tuner_state_t tuner;

    fill_bytes(pcm, sizeof(pcm), 7U);
    TEST_ASSERT_EQUAL_INT(0, tunner_audio_play_prepare(24000U));
    TEST_ASSERT_EQUAL_INT(0, tunner_audio_play_write(pcm, sizeof(pcm), 24000U));
    TEST_ASSERT_TRUE(tuner_test_wait_for_acomp_calls(FAKE_ACOMP_OP_TX_SUBMIT,
                                                     1U, 200U));
    fake_acomp_tuner_get_state(&tuner);
    TEST_ASSERT_EQUAL_UINT32(sizeof(pcm), tuner.last_tx_length);
    TEST_ASSERT_EQUAL_MEMORY(pcm, tuner.last_tx_data, sizeof(pcm));
}

void test_tuner_rx_prebuffer_writes_exact_audio_and_releases_once(void)
{
    uint8_t output[4096];
    fake_acomp_tuner_state_t tuner;
    fake_lisa_audio_snapshot_t audio;

    fill_bytes(output, sizeof(output), 19U);
    TEST_ASSERT_EQUAL_INT(0, tunner_audio_play_prepare(32000U));
    TEST_ASSERT_TRUE(fake_acomp_tuner_inject_rx(1, output, 2048U, 41U));
    tuner_test_wake_worker();
    TEST_ASSERT_TRUE(tuner_test_wait_for_acomp_calls(FAKE_ACOMP_OP_RX_RELEASE,
                                                     1U, 200U));
    fake_lisa_audio_get_snapshot(&audio);
    TEST_ASSERT_EQUAL_UINT(0U, audio.write_calls);

    TEST_ASSERT_TRUE(fake_acomp_tuner_inject_rx(1, &output[2048], 2048U, 42U));
    tuner_test_wake_worker();
    TEST_ASSERT_TRUE(tuner_test_wait_for_audio_writes(2U, 200U));
    fake_lisa_audio_get_snapshot(&audio);
    fake_acomp_tuner_get_state(&tuner);
    TEST_ASSERT_EQUAL_UINT64(sizeof(output), audio.written_bytes);
    TEST_ASSERT_EQUAL_MEMORY(output, audio.written_data, sizeof(output));
    TEST_ASSERT_EQUAL_UINT64(2048U, audio.write_lengths[0]);
    TEST_ASSERT_EQUAL_UINT64(2048U, audio.write_lengths[1]);
    TEST_ASSERT_FALSE(audio.capture_overflow);
    TEST_ASSERT_EQUAL_UINT(2U, tuner.call_count[FAKE_ACOMP_OP_RX_RELEASE]);
    TEST_ASSERT_EQUAL_UINT(0U, tuner.duplicate_rx_releases);
    TEST_ASSERT_EQUAL_UINT(0U, tuner.checked_out_rx_buffers);
}

void test_tuner_drain_succeeds_after_rx_and_times_out_without_rx(void)
{
    uint8_t pcm[512];

    fill_bytes(pcm, sizeof(pcm), 29U);
    TEST_ASSERT_EQUAL_INT(0, tunner_audio_direct_prepare(16000U));
    TEST_ASSERT_EQUAL_INT(512, tunner_audio_direct_write(pcm, sizeof(pcm),
                                                        16000U));
    TEST_ASSERT_TRUE(fake_acomp_tuner_inject_rx(1, pcm, sizeof(pcm), 51U));
    tuner_test_wake_worker();
    TEST_ASSERT_TRUE(tuner_test_wait_for_acomp_calls(FAKE_ACOMP_OP_RX_RELEASE,
                                                     1U, 200U));
    TEST_ASSERT_EQUAL_INT(0, tunner_audio_play_drain(100U));

    TEST_ASSERT_EQUAL_INT(512, tunner_audio_direct_write(pcm, sizeof(pcm),
                                                        16000U));
    TEST_ASSERT_EQUAL_INT(-1, tunner_audio_play_drain(30U));
}

void test_tuner_stop_wakes_worker_and_stops_active_session(void)
{
    TEST_ASSERT_EQUAL_INT(0, tunner_audio_play_prepare(48000U));
    TEST_ASSERT_EQUAL_INT(0, tunner_audio_play_stop());
    TEST_ASSERT_TRUE(tuner_test_wait_for_audio_stops(1U, 200U));
    TEST_ASSERT_TRUE(tuner_test_wait_for_acomp_calls(FAKE_ACOMP_OP_STOP,
                                                     1U, 200U));
}

void test_tuner_stall_switches_to_direct_audio_without_resubmit(void)
{
    uint8_t pcm[512];
    uint8_t output[4096];
    fake_acomp_tuner_state_t before;
    fake_acomp_tuner_state_t after;

    fill_bytes(pcm, sizeof(pcm), 37U);
    fill_bytes(output, sizeof(output), 71U);
    TEST_ASSERT_EQUAL_INT(0, tunner_audio_direct_prepare(16000U));
    TEST_ASSERT_EQUAL_INT(512, tunner_audio_direct_write(pcm, sizeof(pcm),
                                                        16000U));
    TEST_ASSERT_EQUAL_INT(512, tunner_audio_direct_write(pcm, sizeof(pcm),
                                                        16000U));
    vTaskDelay(1U);
    TEST_ASSERT_TRUE(fake_acomp_tuner_inject_rx(1, output, sizeof(output), 61U));
    tuner_test_wake_worker();
    TEST_ASSERT_TRUE(tuner_test_wait_for_audio_writes(2U, 200U));
    vTaskDelay(2501U);
    tuner_test_wake_worker();
    TEST_ASSERT_TRUE(tuner_test_wait_for_acomp_calls(FAKE_ACOMP_OP_STOP,
                                                     1U, 200U));
    fake_acomp_tuner_get_state(&before);
    TEST_ASSERT_EQUAL_INT(512, tunner_audio_direct_write(pcm, sizeof(pcm),
                                                        16000U));
    fake_acomp_tuner_get_state(&after);
    TEST_ASSERT_EQUAL_UINT(before.call_count[FAKE_ACOMP_OP_TX_SUBMIT],
                           after.call_count[FAKE_ACOMP_OP_TX_SUBMIT]);
    TEST_ASSERT_TRUE(tuner_test_wait_for_audio_writes(3U, 200U));
}

void test_tuner_idle_gap_does_not_age_next_inflight_request(void)
{
    uint8_t pcm[512];
    uint8_t output[4096];
    fake_acomp_tuner_state_t before;
    fake_acomp_tuner_state_t after;

    fill_bytes(pcm, sizeof(pcm), 41U);
    fill_bytes(output, sizeof(output), 83U);
    TEST_ASSERT_EQUAL_INT(0, tunner_audio_direct_prepare(16000U));
    TEST_ASSERT_EQUAL_INT(512, tunner_audio_direct_write(pcm, sizeof(pcm),
                                                        16000U));
    TEST_ASSERT_TRUE(fake_acomp_tuner_inject_rx(1, output, sizeof(output), 62U));
    tuner_test_wake_worker();
    TEST_ASSERT_TRUE(tuner_test_wait_for_audio_writes(2U, 200U));

    /* The DAC may stay referenced for echo capture while media is idle. */
    vTaskDelay(2501U);
    fake_acomp_tuner_get_state(&before);

    TEST_ASSERT_EQUAL_INT(512, tunner_audio_direct_write(pcm, sizeof(pcm),
                                                        16000U));
    tuner_test_wake_worker();
    vTaskDelay(1U);
    fake_acomp_tuner_get_state(&after);
    TEST_ASSERT_EQUAL_UINT(before.call_count[FAKE_ACOMP_OP_STOP],
                           after.call_count[FAKE_ACOMP_OP_STOP]);
    TEST_ASSERT_EQUAL_UINT(before.call_count[FAKE_ACOMP_OP_TX_SUBMIT] + 1U,
                           after.call_count[FAKE_ACOMP_OP_TX_SUBMIT]);

    TEST_ASSERT_TRUE(fake_acomp_tuner_inject_rx(1, output, sizeof(output), 63U));
    tuner_test_wake_worker();
    TEST_ASSERT_TRUE(tuner_test_wait_for_audio_writes(4U, 200U));
}

void test_tuner_direct_write_falls_back_when_acomp_init_fails(void)
{
    uint8_t pcm[512];
    fake_lisa_audio_snapshot_t audio;

    fill_bytes(pcm, sizeof(pcm), 43U);
    fake_acomp_tuner_set_result(FAKE_ACOMP_OP_INIT, -73);
    TEST_ASSERT_EQUAL_INT(512, tunner_audio_direct_write(pcm, sizeof(pcm),
                                                        16000U));
    fake_lisa_audio_get_snapshot(&audio);
    TEST_ASSERT_EQUAL_UINT(1U, audio.write_calls);
    TEST_ASSERT_EQUAL_UINT32(256U, audio.write_samples);
    TEST_ASSERT_EQUAL_MEMORY(pcm, audio.write_data, sizeof(pcm));
}

void run_tuner_stream_tests(void)
{
    RUN_TEST(test_tuner_direct_aligned_and_partial_writes_preserve_bytes);
    RUN_TEST(test_tuner_queued_pcm_reaches_acomp_exactly);
    RUN_TEST(test_tuner_rx_prebuffer_writes_exact_audio_and_releases_once);
    RUN_TEST(test_tuner_drain_succeeds_after_rx_and_times_out_without_rx);
    RUN_TEST(test_tuner_stop_wakes_worker_and_stops_active_session);
    RUN_TEST(test_tuner_stall_switches_to_direct_audio_without_resubmit);
    RUN_TEST(test_tuner_idle_gap_does_not_age_next_inflight_request);
    RUN_TEST(test_tuner_direct_write_falls_back_when_acomp_init_fails);
}
