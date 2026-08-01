#include <errno.h>
#include <stdint.h>

#include "acmf.h"
#include "lisa_audio.h"
#include "lisa_device.h"
#include "unity.h"

acmf_card_t *acmf_adapter_track_card(acmf_card_t *card);
acmf_handle_t *acmf_adapter_track_handle(acmf_handle_t *handle);
int acmf_adapter_close_handle(acmf_handle_t *handle);

static const acmf_config_t s_dac_format = {16000, 1, 16};

static acmf_handle_t *open_dac(void)
{
    TEST_ASSERT_NOT_NULL(acmf_adapter_track_card(acmf_card_dac_init()));
    return acmf_adapter_track_handle(acmf_handle_open(
        "dac", ACMF_CAP_OUTPUT, &s_dac_format));
}

void test_card_dac_missing_device_fails_open(void)
{
    fake_lisa_device_set_audio(false, false);
    TEST_ASSERT_NULL(open_dac());
}

void test_card_dac_status_config_and_start_failures_propagate(void)
{
    fake_lisa_audio_set_status(LISA_AUDIO_STATUS_IDLE, -EIO);
    TEST_ASSERT_NULL(open_dac());
}

void test_card_dac_config_failure_propagates_without_start(void)
{
    fake_lisa_audio_snapshot_t snapshot;

    fake_lisa_audio_set_config_result(-EIO);
    TEST_ASSERT_NULL(open_dac());
    fake_lisa_audio_get_snapshot(&snapshot);
    TEST_ASSERT_EQUAL_UINT(1, snapshot.config_calls);
    TEST_ASSERT_EQUAL_UINT(0, snapshot.start_calls);
}

void test_card_dac_start_failure_propagates_from_first_write(void)
{
    const int16_t data[] = {1, -2, 3};
    fake_lisa_audio_snapshot_t snapshot;
    acmf_handle_t *handle;

    handle = open_dac();
    TEST_ASSERT_NOT_NULL(handle);
    fake_lisa_audio_set_start_result(-EIO);
    TEST_ASSERT_EQUAL_INT(-EIO, acmf_handle_write(handle, data, 3));
    fake_lisa_audio_get_snapshot(&snapshot);
    TEST_ASSERT_EQUAL_UINT(1, snapshot.start_calls);
    TEST_ASSERT_EQUAL_UINT(0, snapshot.stop_calls);
}

void test_card_dac_reuses_running_playback(void)
{
    fake_lisa_audio_snapshot_t snapshot;
    acmf_handle_t *handle;

    fake_lisa_audio_set_status(LISA_AUDIO_STATUS_RUNNING, 0);
    handle = open_dac();
    TEST_ASSERT_NOT_NULL(handle);
    fake_lisa_audio_get_snapshot(&snapshot);
    TEST_ASSERT_EQUAL_UINT(1, snapshot.status_calls);
    TEST_ASSERT_EQUAL_UINT(0, snapshot.config_calls);
    TEST_ASSERT_EQUAL_UINT(0, snapshot.start_calls);
    TEST_ASSERT_EQUAL_INT(0, acmf_adapter_close_handle(handle));
    fake_lisa_audio_get_snapshot(&snapshot);
    TEST_ASSERT_EQUAL_UINT(0, snapshot.stop_calls);
}

void test_card_dac_configures_starts_writes_and_stops(void)
{
    const int16_t data[] = {1, -2, 3};
    fake_lisa_audio_snapshot_t snapshot;
    acmf_handle_t *handle = open_dac();

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(3, acmf_handle_write(handle, data, 3));
    fake_lisa_audio_get_snapshot(&snapshot);
    TEST_ASSERT_EQUAL_UINT(1, snapshot.status_calls);
    TEST_ASSERT_EQUAL_UINT(1, snapshot.config_calls);
    TEST_ASSERT_EQUAL_INT(LISA_AUDIO_RATE_16K,
                          snapshot.config.format.sample_rate);
    TEST_ASSERT_EQUAL_INT(LISA_AUDIO_CH_LEFT,
                          snapshot.config.format.channels);
    TEST_ASSERT_EQUAL_INT(LISA_AUDIO_BIT_16,
                          snapshot.config.format.sample_bits);
    TEST_ASSERT_EQUAL_INT8(6, snapshot.config.gain.analog_gain);
    TEST_ASSERT_EQUAL_INT8(-20, snapshot.config.gain.digital_gain);
    TEST_ASSERT_EQUAL_UINT8(12, snapshot.config.buffer_count);
    TEST_ASSERT_EQUAL_UINT16(256, snapshot.config.buffer_samples);
    TEST_ASSERT_EQUAL_UINT32(3, snapshot.write_samples);
    TEST_ASSERT_EQUAL_UINT(sizeof(data), snapshot.write_bytes);
    TEST_ASSERT_EQUAL_INT16_ARRAY(data, snapshot.write_data, 3);
    TEST_ASSERT_EQUAL_INT(0, acmf_adapter_close_handle(handle));
    fake_lisa_audio_get_snapshot(&snapshot);
    TEST_ASSERT_EQUAL_UINT(1, snapshot.stop_calls);
    TEST_ASSERT_EQUAL_UINT(4, snapshot.op_count);
    TEST_ASSERT_EQUAL_INT(FAKE_LISA_AUDIO_OP_CONFIG, snapshot.ops[0]);
    TEST_ASSERT_EQUAL_INT(FAKE_LISA_AUDIO_OP_START, snapshot.ops[1]);
    TEST_ASSERT_EQUAL_INT(FAKE_LISA_AUDIO_OP_WRITE, snapshot.ops[2]);
    TEST_ASSERT_EQUAL_INT(FAKE_LISA_AUDIO_OP_STOP, snapshot.ops[3]);
}

void test_card_dac_open_defers_playback_until_first_write(void)
{
    const int16_t data[] = {1, -2, 3};
    fake_lisa_audio_snapshot_t snapshot;
    acmf_handle_t *handle = open_dac();

    TEST_ASSERT_NOT_NULL(handle);
    fake_lisa_audio_get_snapshot(&snapshot);
    TEST_ASSERT_EQUAL_UINT(0, snapshot.start_calls);
    TEST_ASSERT_EQUAL_UINT(0, snapshot.write_calls);

    TEST_ASSERT_EQUAL_INT(3, acmf_handle_write(handle, data, 3));
    fake_lisa_audio_get_snapshot(&snapshot);
    TEST_ASSERT_EQUAL_UINT(1, snapshot.start_calls);
    TEST_ASSERT_EQUAL_UINT(1, snapshot.write_calls);
    TEST_ASSERT_EQUAL_INT(0, acmf_adapter_close_handle(handle));
}

void test_card_dac_first_write_starts_playback_and_repeated_write_is_idempotent(void)
{
    const int16_t data[] = {1, -2, 3};
    fake_lisa_audio_snapshot_t snapshot;
    acmf_handle_t *handle = open_dac();

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(3, acmf_handle_write(handle, data, 3));
    TEST_ASSERT_EQUAL_INT(3, acmf_handle_write(handle, data, 3));

    fake_lisa_audio_get_snapshot(&snapshot);
    TEST_ASSERT_EQUAL_UINT(1, snapshot.start_calls);
    TEST_ASSERT_EQUAL_UINT(2, snapshot.write_calls);
    TEST_ASSERT_EQUAL_INT(0, acmf_adapter_close_handle(handle));
}

void test_card_dac_write_error_is_not_reported_as_success(void)
{
    const int16_t data[] = {1, 2};
    acmf_handle_t *handle = open_dac();

    TEST_ASSERT_NOT_NULL(handle);
    fake_lisa_audio_set_write_result(-EIO);
    TEST_ASSERT_EQUAL_INT(-EIO, acmf_handle_write(handle, data, 2));
}

void test_card_dac_hw_config_validates_format_and_fixed_rate(void)
{
    acmf_hw_config_t config = {0};
    acmf_handle_t *handle = open_dac();

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_get_hw_config(handle, &config));
    TEST_ASSERT_EQUAL_UINT32(16000, config.sample_rate);
    TEST_ASSERT_EQUAL_UINT8(1, config.channels);
    TEST_ASSERT_EQUAL_UINT8(16, config.bits_per_sample);
    TEST_ASSERT_EQUAL_INT(-EINVAL, acmf_handle_set_hw_config(
                                       handle, &(acmf_hw_config_t){16000, 2, 16}));
    TEST_ASSERT_EQUAL_INT(-EINVAL, acmf_handle_set_hw_config(
                                       handle, &(acmf_hw_config_t){16000, 1, 24}));
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_set_hw_config(
                                  handle, &(acmf_hw_config_t){0, 1, 16}));
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_set_hw_config(
                                  handle, &(acmf_hw_config_t){16000, 1, 16}));
    TEST_ASSERT_EQUAL_INT(-ENOTSUP, acmf_handle_set_hw_config(
                                        handle, &(acmf_hw_config_t){48000, 1, 16}));
    TEST_ASSERT_EQUAL_INT(-EINVAL, acmf_handle_set_hw_config(handle, NULL));
}

void run_card_dac_tests(void)
{
    RUN_TEST(test_card_dac_missing_device_fails_open);
    RUN_TEST(test_card_dac_status_config_and_start_failures_propagate);
    RUN_TEST(test_card_dac_config_failure_propagates_without_start);
    RUN_TEST(test_card_dac_start_failure_propagates_from_first_write);
    RUN_TEST(test_card_dac_reuses_running_playback);
    RUN_TEST(test_card_dac_configures_starts_writes_and_stops);
    RUN_TEST(test_card_dac_open_defers_playback_until_first_write);
    RUN_TEST(test_card_dac_first_write_starts_playback_and_repeated_write_is_idempotent);
    RUN_TEST(test_card_dac_write_error_is_not_reported_as_success);
    RUN_TEST(test_card_dac_hw_config_validates_format_and_fixed_rate);
}
