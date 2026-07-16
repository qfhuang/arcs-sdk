#include <errno.h>
#include <stdint.h>

#include "acmf.h"
#include "lisa_device.h"
#include "lisa_i2s.h"
#include "unity.h"

acmf_card_t *acmf_adapter_track_card(acmf_card_t *card);
acmf_handle_t *acmf_adapter_track_handle(acmf_handle_t *handle);
int acmf_adapter_close_handle(acmf_handle_t *handle);

static const acmf_config_t s_i2s_format = {16000, 1, 16};

static acmf_handle_t *open_i2s(void)
{
    TEST_ASSERT_NOT_NULL(acmf_adapter_track_card(acmf_card_i2s_init()));
    return acmf_adapter_track_handle(acmf_handle_open(
        "i2s", ACMF_CAP_INPUT | ACMF_CAP_OUTPUT, &s_i2s_format));
}

void test_card_i2s_missing_device_fails_open(void)
{
    fake_lisa_device_set_i2s(false, false);
    TEST_ASSERT_NULL(open_i2s());
}

void test_card_i2s_write_rounds_to_words(void)
{
    /* The fourth sample is host-only padding: production rounds 6 bytes to
     * two words and may otherwise read beyond an exact three-sample buffer. */
    const int16_t data[] = {1, 2, 3, 4};
    fake_lisa_i2s_snapshot_t snapshot;
    acmf_handle_t *handle = open_i2s();

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(3, acmf_handle_write(handle, data, 3));
    fake_lisa_i2s_get_snapshot(&snapshot);
    TEST_ASSERT_EQUAL_UINT32(2, snapshot.write_words);
    TEST_ASSERT_EQUAL_UINT(8, snapshot.write_bytes);
    TEST_ASSERT_EQUAL_UINT32(100, snapshot.write_timeout_ms);
    TEST_ASSERT_EQUAL_INT16_ARRAY(data, snapshot.write_data, 3);
}

void test_card_i2s_write_errors_and_timeout_propagate(void)
{
    const int16_t data[] = {1, 2};
    acmf_handle_t *handle = open_i2s();

    TEST_ASSERT_NOT_NULL(handle);
    fake_lisa_i2s_set_write_result(LISA_DEVICE_ERR_TIMEOUT);
    TEST_ASSERT_EQUAL_INT(LISA_DEVICE_ERR_TIMEOUT,
                          acmf_handle_write(handle, data, 2));
    fake_lisa_i2s_set_write_result(-EIO);
    TEST_ASSERT_EQUAL_INT(-EIO, acmf_handle_write(handle, data, 2));
}

void test_card_i2s_read_copies_dma_samples(void)
{
    const int16_t input[] = {1, -2, 3};
    int16_t output[3] = {0};
    acmf_handle_t *handle = open_i2s();

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_TRUE(fake_lisa_i2s_set_dma(input, sizeof(input)));
    TEST_ASSERT_EQUAL_INT(3, acmf_handle_read(handle, output, 3, 25));
    TEST_ASSERT_EQUAL_INT16_ARRAY(input, output, 3);
}

void test_card_i2s_read_error_and_empty_dma_semantics(void)
{
    int16_t output[2] = {11, 12};
    fake_lisa_i2s_snapshot_t snapshot;
    acmf_handle_t *handle = open_i2s();

    TEST_ASSERT_NOT_NULL(handle);
    fake_lisa_i2s_set_read_result(-EIO);
    TEST_ASSERT_EQUAL_INT(-EIO, acmf_handle_read(handle, output, 2, 17));
    fake_lisa_i2s_set_read_result(0);
    fake_lisa_i2s_set_dma_null(sizeof(output));
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_read(handle, output, 2, 18));
    TEST_ASSERT_TRUE(fake_lisa_i2s_set_dma(NULL, 0));
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_read(handle, output, 2, 19));
    fake_lisa_i2s_get_snapshot(&snapshot);
    TEST_ASSERT_EQUAL_UINT(3, snapshot.read_calls);
    TEST_ASSERT_EQUAL_UINT32(19, snapshot.read_timeout_ms);
    TEST_ASSERT_EQUAL_INT16(11, output[0]);
    TEST_ASSERT_EQUAL_INT16(12, output[1]);
}

void test_card_i2s_read_truncates_dma_to_requested_samples(void)
{
    const int16_t input[] = {1, 2, 3, 4};
    int16_t output[2] = {0};
    acmf_handle_t *handle = open_i2s();

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_TRUE(fake_lisa_i2s_set_dma(input, sizeof(input)));
    TEST_ASSERT_EQUAL_INT(2, acmf_handle_read(handle, output, 2, 0));
    TEST_ASSERT_EQUAL_INT16_ARRAY(input, output, 2);
}

void test_card_i2s_ignores_trailing_partial_sample(void)
{
    const uint8_t input[] = {1, 0, 2};
    int16_t output[2] = {0};
    acmf_handle_t *handle = open_i2s();

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_TRUE(fake_lisa_i2s_set_dma(input, sizeof(input)));
    TEST_ASSERT_EQUAL_INT(1, acmf_handle_read(handle, output, 2, 0));
    TEST_ASSERT_EQUAL_INT16(1, output[0]);
}

void test_card_i2s_fixed_config_set_semantics_and_close(void)
{
    int16_t sample = 1;
    acmf_hw_config_t config = {0};
    acmf_handle_t *handle = open_i2s();

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_get_hw_config(handle, &config));
    TEST_ASSERT_EQUAL_UINT32(16000, config.sample_rate);
    TEST_ASSERT_EQUAL_UINT8(1, config.channels);
    TEST_ASSERT_EQUAL_UINT8(16, config.bits_per_sample);
    TEST_ASSERT_EQUAL_INT(-ENOTSUP,
                          acmf_handle_set_hw_config(handle, &config));
    TEST_ASSERT_EQUAL_INT(-EINVAL, acmf_handle_read(handle, NULL, 1, 0));
    TEST_ASSERT_EQUAL_INT(-EINVAL, acmf_handle_write(handle, NULL, 1));
    TEST_ASSERT_EQUAL_INT(0, acmf_adapter_close_handle(handle));
    TEST_ASSERT_EQUAL_INT(-ENODEV, acmf_handle_write(handle, &sample, 1));
}

void test_card_i2s_fake_dma_overflow_is_guarded(void)
{
    TEST_ASSERT_FALSE(fake_lisa_i2s_set_dma(
        "x", FAKE_LISA_I2S_DATA_MAX_BYTES + 1U));
}

void run_card_i2s_tests(void)
{
    RUN_TEST(test_card_i2s_missing_device_fails_open);
    RUN_TEST(test_card_i2s_write_rounds_to_words);
    RUN_TEST(test_card_i2s_write_errors_and_timeout_propagate);
    RUN_TEST(test_card_i2s_read_copies_dma_samples);
    RUN_TEST(test_card_i2s_read_error_and_empty_dma_semantics);
    RUN_TEST(test_card_i2s_read_truncates_dma_to_requested_samples);
    RUN_TEST(test_card_i2s_ignores_trailing_partial_sample);
    RUN_TEST(test_card_i2s_fixed_config_set_semantics_and_close);
    RUN_TEST(test_card_i2s_fake_dma_overflow_is_guarded);
}
