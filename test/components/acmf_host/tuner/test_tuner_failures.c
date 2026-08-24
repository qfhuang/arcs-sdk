#include <errno.h>
#include <stdint.h>
#include <string.h>

#include "fake_acomp_tuner.h"
#include "fake_freertos.h"
#include "fake_runtime.h"
#include "lisa_audio.h"
#include "lisa_device.h"
#include "test_tuner_support.h"
#include "tunner_audio_play.h"
#include "unity.h"

static void reset_failure_session(void)
{
    TEST_ASSERT_TRUE(tuner_test_shutdown_production());
    TEST_ASSERT_TRUE(tuner_test_runtime_model_is_clean());
    fake_freertos_reset();
    fake_acomp_tuner_reset();
    tuner_test_reset_fakes();
}

static void assert_no_persistent_param(void)
{
    fake_acomp_tuner_state_t tuner;

    fake_acomp_tuner_get_state(&tuner);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        0U, tuner.call_count[FAKE_ACOMP_OP_SET_PARAM],
        "ordinary failure test inherited process-global tuner parameters");
}

static void assert_retry_session_ready(unsigned config_calls,
                                       unsigned start_calls)
{
    fake_lisa_audio_snapshot_t audio;
    fake_acomp_tuner_state_t tuner;

    fake_lisa_audio_get_snapshot(&audio);
    fake_acomp_tuner_get_state(&tuner);
    TEST_ASSERT_EQUAL_UINT(config_calls, audio.config_calls);
    TEST_ASSERT_EQUAL_UINT(start_calls, audio.start_calls);
    TEST_ASSERT_TRUE(audio.playback_started);
    TEST_ASSERT_EQUAL_UINT(1U, tuner.registered_callbacks);
    TEST_ASSERT_GREATER_OR_EQUAL_UINT(2U,
                                      tuner.call_count[FAKE_ACOMP_OP_STREAM_ENABLE]);
    TEST_ASSERT_GREATER_OR_EQUAL_UINT(1U,
                                      tuner.call_count[FAKE_ACOMP_OP_START]);
    TEST_ASSERT_EQUAL_UINT8(1U, tuner.last_enable);
    TEST_ASSERT_EQUAL_UINT(0U, tuner.call_count[FAKE_ACOMP_OP_SET_PARAM]);
}

void test_tuner_set_param_validates_and_applies_preinit_and_live_overrides(void)
{
    uint8_t first[512];
    uint8_t second[7] = {9U, 8U, 7U, 6U, 5U, 4U, 3U};
    uint8_t rejected[3] = {0xdeU, 0xadU, 0x55U};
    fake_acomp_tuner_state_t tuner;

    memset(first, 0xa5, sizeof(first));
    TEST_ASSERT_EQUAL_INT(-1, tunner_audio_play_set_param(NULL, 1U));
    TEST_ASSERT_EQUAL_INT(-1, tunner_audio_play_set_param(first, 0U));
    TEST_ASSERT_EQUAL_INT(-1, tunner_audio_play_set_param(first, 513U));
    TEST_ASSERT_EQUAL_INT(0, tunner_audio_play_set_param(first, sizeof(first)));
    fake_acomp_tuner_get_state(&tuner);
    TEST_ASSERT_EQUAL_UINT(0U, tuner.call_count[FAKE_ACOMP_OP_SET_PARAM]);

    TEST_ASSERT_EQUAL_INT(0, tunner_audio_play_prepare(16000U));
    fake_acomp_tuner_get_state(&tuner);
    TEST_ASSERT_EQUAL_UINT(1U, tuner.call_count[FAKE_ACOMP_OP_SET_PARAM]);
    TEST_ASSERT_EQUAL_UINT32(sizeof(first), tuner.last_param_length);
    TEST_ASSERT_EQUAL_MEMORY(first, tuner.last_param, sizeof(first));

    TEST_ASSERT_EQUAL_INT(0, tunner_audio_play_set_param(second, sizeof(second)));
    fake_acomp_tuner_get_state(&tuner);
    TEST_ASSERT_EQUAL_UINT(2U, tuner.call_count[FAKE_ACOMP_OP_SET_PARAM]);
    TEST_ASSERT_EQUAL_UINT32(sizeof(second), tuner.last_param_length);
    TEST_ASSERT_EQUAL_MEMORY(second, tuner.last_param, sizeof(second));

    fake_acomp_tuner_set_result(FAKE_ACOMP_OP_SET_PARAM, -77);
    TEST_ASSERT_EQUAL_INT(-77,
                          tunner_audio_play_set_param(rejected,
                                                     sizeof(rejected)));
    fake_acomp_tuner_set_result(FAKE_ACOMP_OP_SET_PARAM, 0);

    TEST_ASSERT_TRUE(tuner_test_shutdown_production());
    TEST_ASSERT_TRUE(tuner_test_runtime_model_is_clean());
    fake_freertos_reset();
    fake_acomp_tuner_reset();
    tuner_test_reset_fakes();

    TEST_ASSERT_EQUAL_INT(0, tunner_audio_play_prepare(16000U));
    fake_acomp_tuner_get_state(&tuner);
    TEST_ASSERT_EQUAL_UINT(1U, tuner.call_count[FAKE_ACOMP_OP_SET_PARAM]);
    TEST_ASSERT_EQUAL_UINT32(sizeof(second), tuner.last_param_length);
    TEST_ASSERT_EQUAL_MEMORY(second, tuner.last_param, sizeof(second));
}

void test_tuner_audio_prepare_failures_return_exact_errors_and_retry(void)
{
    fake_lisa_audio_snapshot_t audio;

    assert_no_persistent_param();
    TEST_ASSERT_EQUAL_INT(-1, tunner_audio_play_prepare(44100U));
    TEST_ASSERT_EQUAL_INT(0, tunner_audio_play_prepare(48000U));
    assert_retry_session_ready(1U, 1U);
    reset_failure_session();

    fake_lisa_device_set_audio(false, false);
    TEST_ASSERT_EQUAL_INT(-1, tunner_audio_play_prepare(16000U));
    fake_lisa_device_set_audio(true, true);
    TEST_ASSERT_EQUAL_INT(0, tunner_audio_play_prepare(16000U));
    assert_retry_session_ready(1U, 1U);
    reset_failure_session();

    fake_lisa_device_set_audio(true, false);
    TEST_ASSERT_EQUAL_INT(-1, tunner_audio_play_prepare(16000U));
    fake_lisa_device_set_audio(true, true);
    TEST_ASSERT_EQUAL_INT(0, tunner_audio_play_prepare(16000U));
    assert_retry_session_ready(1U, 1U);
    reset_failure_session();

    fake_lisa_audio_set_config_result(-EIO);
    TEST_ASSERT_EQUAL_INT(-EIO, tunner_audio_play_prepare(16000U));
    fake_lisa_audio_get_snapshot(&audio);
    TEST_ASSERT_EQUAL_UINT(1U, audio.config_calls);
    TEST_ASSERT_EQUAL_UINT(0U, audio.start_calls);
    fake_lisa_audio_set_config_result(0);
    TEST_ASSERT_EQUAL_INT(0, tunner_audio_play_prepare(16000U));
    assert_retry_session_ready(2U, 1U);
    reset_failure_session();

    fake_lisa_audio_set_start_result(-EBUSY);
    TEST_ASSERT_EQUAL_INT(-EBUSY, tunner_audio_play_prepare(16000U));
    fake_lisa_audio_get_snapshot(&audio);
    TEST_ASSERT_EQUAL_UINT(1U, audio.config_calls);
    TEST_ASSERT_EQUAL_UINT(1U, audio.start_calls);
    TEST_ASSERT_FALSE(audio.playback_started);
    fake_lisa_audio_set_start_result(0);
    TEST_ASSERT_EQUAL_INT(0, tunner_audio_play_prepare(16000U));
    assert_retry_session_ready(2U, 2U);
    reset_failure_session();
}

void test_tuner_stop_failure_retries_and_write_recovers(void)
{
    uint8_t pcm[512] = {0};
    fake_lisa_audio_snapshot_t audio;

    TEST_ASSERT_EQUAL_INT(0, tunner_audio_play_prepare(16000U));
    fake_lisa_audio_set_stop_result(-EBUSY);
    TEST_ASSERT_EQUAL_INT(-EBUSY, tunner_audio_play_stop_sync());
    TEST_ASSERT_EQUAL_INT(-EBUSY,
                          tunner_audio_play_write(pcm, sizeof(pcm), 16000U));

    fake_lisa_audio_get_snapshot(&audio);
    TEST_ASSERT_TRUE(audio.playback_started);
    TEST_ASSERT_EQUAL_UINT(0U, audio.write_calls);

    fake_lisa_audio_set_stop_result(0);
    TEST_ASSERT_EQUAL_INT(0,
                          tunner_audio_play_write(pcm, sizeof(pcm), 16000U));
    fake_lisa_audio_get_snapshot(&audio);
    TEST_ASSERT_TRUE(audio.playback_started);
    TEST_ASSERT_EQUAL_UINT(2U, audio.start_calls);
}

void test_tuner_acomp_prepare_failure_matrix_cleans_and_retries(void)
{
    typedef struct {
        fake_acomp_tuner_operation_t operation;
        unsigned nth;
        int expected;
    } failure_case_t;
    static const failure_case_t cases[] = {
        {FAKE_ACOMP_OP_INIT, 1U, -101},
        {FAKE_ACOMP_OP_ADD_CALLBACK, 1U, -1},
        {FAKE_ACOMP_OP_STREAM_ENABLE, 1U, -1},
        {FAKE_ACOMP_OP_STREAM_ENABLE, 2U, -1},
        {FAKE_ACOMP_OP_START, 1U, -1},
        {FAKE_ACOMP_OP_SET_SAMPLERATE, 1U, -1},
        {FAKE_ACOMP_OP_SET_VOLUME, 1U, -1},
        {FAKE_ACOMP_OP_ENABLE, 1U, -1},
    };

    assert_no_persistent_param();
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        fake_acomp_tuner_state_t tuner;

        fake_acomp_tuner_fail_on_call(cases[i].operation, cases[i].nth, -101);
        TEST_ASSERT_EQUAL_INT(cases[i].expected,
                              tunner_audio_play_prepare(16000U));
        TEST_ASSERT_EQUAL_INT(0, tunner_audio_play_prepare(16000U));
        fake_acomp_tuner_get_state(&tuner);
        TEST_ASSERT_EQUAL_UINT(1U, tuner.registered_callbacks);
        TEST_ASSERT_GREATER_OR_EQUAL_UINT(
            2U, tuner.call_count[FAKE_ACOMP_OP_STREAM_ENABLE]);
        TEST_ASSERT_GREATER_OR_EQUAL_UINT(1U,
                                          tuner.call_count[FAKE_ACOMP_OP_START]);
        TEST_ASSERT_EQUAL_FLOAT(16000.0f, tuner.last_samplerate);
        TEST_ASSERT_EQUAL_FLOAT(1.0f, tuner.last_volume);
        TEST_ASSERT_EQUAL_UINT8(1U, tuner.last_enable);
        TEST_ASSERT_EQUAL_UINT(0U, tuner.call_count[FAKE_ACOMP_OP_SET_PARAM]);
        reset_failure_session();
    }
}

void test_tuner_param_failure_during_prepare_stops_new_tuner(void)
{
    uint8_t param[4] = {1U, 2U, 3U, 4U};
    fake_acomp_tuner_state_t tuner;

    TEST_ASSERT_EQUAL_INT(0, tunner_audio_play_set_param(param, sizeof(param)));
    fake_acomp_tuner_set_result(FAKE_ACOMP_OP_SET_PARAM, -77);
    TEST_ASSERT_EQUAL_INT(-1, tunner_audio_play_prepare(16000U));
    fake_acomp_tuner_get_state(&tuner);
    TEST_ASSERT_EQUAL_UINT(1U, tuner.call_count[FAKE_ACOMP_OP_SET_PARAM]);
    TEST_ASSERT_EQUAL_UINT(1U, tuner.call_count[FAKE_ACOMP_OP_STOP]);
    TEST_ASSERT_EQUAL_UINT(2U, tuner.call_count[FAKE_ACOMP_OP_STREAM_DISABLE]);
    TEST_ASSERT_EQUAL_UINT(1U, tuner.call_count[FAKE_ACOMP_OP_REMOVE_CALLBACK]);
    TEST_ASSERT_EQUAL_UINT(1U, tuner.call_count[FAKE_ACOMP_OP_CLEANUP]);
}

void test_tuner_tx_alloc_short_and_submit_failures_report_ownership(void)
{
    uint8_t pcm[512];
    fake_acomp_tuner_state_t tuner;

    memset(pcm, 0x3c, sizeof(pcm));
    assert_no_persistent_param();
    TEST_ASSERT_EQUAL_INT(0, tunner_audio_direct_prepare(16000U));
    assert_no_persistent_param();
    fake_acomp_tuner_set_result(FAKE_ACOMP_OP_TX_ALLOC, -1);
    TEST_ASSERT_EQUAL_INT(0, tunner_audio_direct_write(pcm, sizeof(pcm), 16000U));
    fake_acomp_tuner_get_state(&tuner);
    TEST_ASSERT_EQUAL_UINT(0U, tuner.outstanding_tx_buffers);

    fake_acomp_tuner_set_result(FAKE_ACOMP_OP_TX_ALLOC, 0);
    fake_acomp_tuner_set_tx_buffer_size(256U);
    TEST_ASSERT_EQUAL_INT(0, tunner_audio_direct_write(pcm, sizeof(pcm), 16000U));
    fake_acomp_tuner_get_state(&tuner);
    TEST_ASSERT_EQUAL_UINT(1U, tuner.outstanding_tx_buffers);
    TEST_ASSERT_EQUAL_UINT(1U, fake_acomp_tuner_release_abandoned_buffers());

    fake_acomp_tuner_set_tx_buffer_size(2560U);
    fake_acomp_tuner_set_result(FAKE_ACOMP_OP_TX_SUBMIT, -1);
    TEST_ASSERT_EQUAL_INT(0, tunner_audio_direct_write(pcm, sizeof(pcm), 16000U));
    fake_acomp_tuner_get_state(&tuner);
    TEST_ASSERT_EQUAL_UINT(1U, tuner.outstanding_tx_buffers);
    TEST_ASSERT_EQUAL_UINT(1U, fake_acomp_tuner_release_abandoned_buffers());
}

void test_tuner_worker_submit_failure_falls_back_after_submit(void)
{
    uint8_t pcm[512];
    fake_runtime_state_t runtime;
    fake_acomp_tuner_state_t tuner;
    fake_lisa_audio_snapshot_t audio;
    size_t submit_pos = FAKE_CALL_HISTORY_MAX;
    size_t write_pos = FAKE_CALL_HISTORY_MAX;

    memset(pcm, 0x69, sizeof(pcm));
    assert_no_persistent_param();
    TEST_ASSERT_EQUAL_INT(0, tunner_audio_play_prepare(16000U));
    assert_no_persistent_param();
    fake_acomp_tuner_set_result(FAKE_ACOMP_OP_TX_SUBMIT, -1);
    TEST_ASSERT_EQUAL_INT(0, tunner_audio_play_write(pcm, sizeof(pcm), 16000U));
    TEST_ASSERT_TRUE(tuner_test_wait_for_audio_writes(1U, 200U));
    fake_acomp_tuner_get_state(&tuner);
    fake_lisa_audio_get_snapshot(&audio);
    TEST_ASSERT_EQUAL_UINT(1U, tuner.outstanding_tx_buffers);
    TEST_ASSERT_EQUAL_UINT(1U, fake_acomp_tuner_release_abandoned_buffers());
    TEST_ASSERT_TRUE(tuner_test_shutdown_production());
    runtime = g_fake_runtime;
    for (size_t i = 0; i < runtime.call_count; ++i) {
        if (runtime.calls[i] == FAKE_CALL_TUNER_TX_SUBMIT &&
            submit_pos == FAKE_CALL_HISTORY_MAX) {
            submit_pos = i;
        }
        if (runtime.calls[i] == FAKE_CALL_AUDIO_WRITE &&
            write_pos == FAKE_CALL_HISTORY_MAX) {
            write_pos = i;
        }
    }
    TEST_ASSERT_LESS_THAN(write_pos, submit_pos);
    TEST_ASSERT_EQUAL_MEMORY(pcm, audio.write_data, sizeof(pcm));
}

void test_tuner_rx_get_retries_and_release_failure_exposes_owner(void)
{
    uint8_t output[512];
    fake_acomp_tuner_state_t tuner;

    memset(output, 0x81, sizeof(output));
    assert_no_persistent_param();
    TEST_ASSERT_EQUAL_INT(0, tunner_audio_play_prepare(16000U));
    assert_no_persistent_param();
    fake_acomp_tuner_set_result(FAKE_ACOMP_OP_RX_GET, -1);
    TEST_ASSERT_TRUE(fake_acomp_tuner_inject_rx(1, output, sizeof(output), 88U));
    tuner_test_wake_worker();
    TEST_ASSERT_FALSE(tuner_test_wait_for_acomp_calls(FAKE_ACOMP_OP_RX_RELEASE,
                                                      1U, 20U));
    fake_acomp_tuner_set_result(FAKE_ACOMP_OP_RX_GET, 0);
    fake_acomp_tuner_set_result(FAKE_ACOMP_OP_RX_RELEASE, -1);
    tuner_test_wake_worker();
    TEST_ASSERT_TRUE(tuner_test_wait_for_acomp_calls(FAKE_ACOMP_OP_RX_RELEASE,
                                                     1U, 200U));
    fake_acomp_tuner_get_state(&tuner);
    TEST_ASSERT_EQUAL_UINT(1U, tuner.checked_out_rx_buffers);
    TEST_ASSERT_EQUAL_UINT(1U, fake_acomp_tuner_release_abandoned_buffers());
}

void test_tuner_audio_write_failure_propagates_from_direct_fallback(void)
{
    uint8_t pcm[512];

    memset(pcm, 0x44, sizeof(pcm));
    assert_no_persistent_param();
    fake_acomp_tuner_set_result(FAKE_ACOMP_OP_INIT, -1);
    fake_lisa_audio_set_write_result(-EIO);
    TEST_ASSERT_EQUAL_INT(-1, tunner_audio_direct_write(pcm, sizeof(pcm),
                                                       16000U));
}

void run_tuner_failure_tests(void)
{
    RUN_TEST(test_tuner_audio_prepare_failures_return_exact_errors_and_retry);
    RUN_TEST(test_tuner_stop_failure_retries_and_write_recovers);
    RUN_TEST(test_tuner_acomp_prepare_failure_matrix_cleans_and_retries);
    RUN_TEST(test_tuner_tx_alloc_short_and_submit_failures_report_ownership);
    RUN_TEST(test_tuner_worker_submit_failure_falls_back_after_submit);
    RUN_TEST(test_tuner_rx_get_retries_and_release_failure_exposes_owner);
    RUN_TEST(test_tuner_audio_write_failure_propagates_from_direct_fallback);
}

void run_tuner_persistent_param_tests(void)
{
    /* These tests mutate production state that intentionally survives deinit.
     * The valid override is last so only the final value remains observable. */
    RUN_TEST(test_tuner_param_failure_during_prepare_stops_new_tuner);
    RUN_TEST(test_tuner_set_param_validates_and_applies_preinit_and_live_overrides);
}
