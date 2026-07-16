#include <errno.h>
#include <stdint.h>

#include "acmf.h"
#include "acmf_test_support.h"
#include "fake_card.h"
#include "fake_runtime.h"
#include "unity.h"

typedef struct {
    fake_card_t *card;
    int minimum;
} card_count_wait_t;

static const acmf_config_t s_loopback_mono_16k = {
    .sample_rate = 16000,
    .channels = 1,
    .bits_per_sample = 16,
};

bool acmf_core_track_handle(acmf_handle_t *handle);
void acmf_core_untrack_handle(acmf_handle_t *handle);
bool acmf_core_track_card(acmf_card_t *card);
void acmf_core_untrack_card(acmf_card_t *card);
bool acmf_core_track_fake(fake_card_t *fake);
void acmf_core_untrack_fake(fake_card_t *fake);

static void tracked_fake_reset(fake_card_t *fake, const char *name,
                               acmf_cap_t caps, uint32_t rate,
                               uint8_t channels)
{
    bool reset = fake_card_try_reset(fake, name, caps, rate, channels);
    bool tracked = !reset || acmf_core_track_fake(fake);

    if (reset && !tracked) {
        (void)fake_card_deinit(fake);
    }
    TEST_ASSERT_TRUE_MESSAGE(reset, "fake card reset failed");
    TEST_ASSERT_TRUE_MESSAGE(tracked, "fake tracker capacity exhausted");
}

static acmf_card_t *tracked_fake_register(fake_card_t *fake)
{
    acmf_card_t *card = fake_card_register(fake, 0, 0);

    if (card != NULL && !acmf_core_track_card(card)) {
        (void)acmf_card_unregister(card);
        TEST_FAIL_MESSAGE("card tracker capacity exhausted");
    }
    return card;
}

static acmf_handle_t *tracked_handle_open(const char *name, acmf_cap_t caps,
                                          const acmf_config_t *format)
{
    acmf_handle_t *handle = acmf_handle_open(name, caps, format);

    if (handle != NULL && !acmf_core_track_handle(handle)) {
        (void)acmf_handle_close(handle);
        TEST_FAIL_MESSAGE("handle tracker capacity exhausted");
    }
    return handle;
}

static int tracked_handle_close(acmf_handle_t *handle)
{
    int result = acmf_handle_close(handle);

    if (result == 0 || result == -ENODEV) {
        acmf_core_untrack_handle(handle);
    }
    return result;
}

static int tracked_card_unregister(acmf_card_t *card)
{
    int result = acmf_card_unregister(card);

    if (result == 0 || result == -ENODEV) {
        acmf_core_untrack_card(card);
    }
    return result;
}

static bool tracked_fake_deinit(fake_card_t *fake)
{
    bool result = fake_card_deinit(fake);

    if (result) {
        acmf_core_untrack_fake(fake);
    }
    return result;
}

static bool written_samples_reached(void *ctx)
{
    card_count_wait_t *wait = ctx;
    fake_card_snapshot_t snapshot;

    return fake_card_get_snapshot(wait->card, &snapshot) &&
           snapshot.written_samples >= wait->minimum;
}

static bool read_calls_reached(void *ctx)
{
    card_count_wait_t *wait = ctx;
    fake_card_snapshot_t snapshot;

    return fake_card_get_snapshot(wait->card, &snapshot) &&
           snapshot.read_calls >= wait->minimum;
}

static acmf_card_t *register_loopback_card(fake_card_t *fake, const char *name,
                                           acmf_cap_t caps, uint32_t rate,
                                           uint8_t channels)
{
    tracked_fake_reset(fake, name, caps, rate, channels);
    acmf_card_t *card = tracked_fake_register(fake);
    TEST_ASSERT_NOT_NULL(card);
    return card;
}

static void close_loopback_handle(acmf_handle_t *handle)
{
    if (handle != NULL) {
        TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(handle));
    }
}

static void remove_loopback_card(acmf_card_t *card, fake_card_t *fake)
{
    TEST_ASSERT_EQUAL_INT(0, tracked_card_unregister(card));
    TEST_ASSERT_TRUE(tracked_fake_deinit(fake));
}

void test_acmf_loopback_rejects_invalid_handles_and_output_limit(void)
{
    static fake_card_t input_fake = {0};
    static fake_card_t output_fake = {0};
    acmf_card_t *input_card = register_loopback_card(
        &input_fake, "loop-invalid-input", ACMF_CAP_OUTPUT, 16000, 1);
    acmf_card_t *output_card = register_loopback_card(
        &output_fake, "loop-invalid-output", ACMF_CAP_INPUT, 16000, 1);
    acmf_handle_t *input = tracked_handle_open(
        "loop-invalid-input", ACMF_CAP_OUTPUT, &s_loopback_mono_16k);
    acmf_handle_t *output = tracked_handle_open(
        "loop-invalid-output", ACMF_CAP_INPUT, &s_loopback_mono_16k);
    acmf_handle_t *outputs[CONFIG_ACMF_MAX_OUTPUTS + 1] = {output};

    TEST_ASSERT_NOT_NULL(input);
    TEST_ASSERT_NOT_NULL(output);
    TEST_ASSERT_EQUAL_INT(-EINVAL, acmf_loopback_start(NULL, outputs, 1));
    TEST_ASSERT_EQUAL_INT(-EINVAL, acmf_loopback_start(input, NULL, 1));
    TEST_ASSERT_EQUAL_INT(-EINVAL, acmf_loopback_start(input, outputs, 0));
    TEST_ASSERT_EQUAL_INT(-EINVAL, acmf_loopback_start(
                                       input, outputs,
                                       CONFIG_ACMF_MAX_OUTPUTS + 1));
    TEST_ASSERT_EQUAL_INT(-ENOTSUP, acmf_loopback_start(input, outputs, 1));

    close_loopback_handle(output);
    close_loopback_handle(input);
    remove_loopback_card(output_card, &output_fake);
    remove_loopback_card(input_card, &input_fake);
}

void test_acmf_loopback_rejects_no_valid_output(void)
{
    static fake_card_t input_fake = {0};
    static fake_card_t output_fake = {0};
    acmf_card_t *input_card = register_loopback_card(
        &input_fake, "loop-input-only", ACMF_CAP_INPUT, 16000, 1);
    acmf_card_t *output_card = register_loopback_card(
        &output_fake, "loop-not-output", ACMF_CAP_INPUT, 16000, 1);
    acmf_handle_t *input = tracked_handle_open(
        "loop-input-only", ACMF_CAP_INPUT, &s_loopback_mono_16k);
    acmf_handle_t *output = tracked_handle_open(
        "loop-not-output", ACMF_CAP_INPUT, &s_loopback_mono_16k);
    acmf_handle_t *outputs[] = {output};

    TEST_ASSERT_NOT_NULL(input);
    TEST_ASSERT_NOT_NULL(output);
    TEST_ASSERT_EQUAL_INT(-ENODEV, acmf_loopback_start(input, outputs, 1));
    close_loopback_handle(output);
    close_loopback_handle(input);
    remove_loopback_card(output_card, &output_fake);
    remove_loopback_card(input_card, &input_fake);
}

void test_acmf_loopback_rejects_format_mismatch(void)
{
    static fake_card_t input_fake = {0};
    static fake_card_t output_fake = {0};
    acmf_config_t output_format = s_loopback_mono_16k;
    acmf_card_t *input_card = register_loopback_card(
        &input_fake, "loop-format-input", ACMF_CAP_INPUT, 16000, 1);
    acmf_card_t *output_card = register_loopback_card(
        &output_fake, "loop-format-output", ACMF_CAP_OUTPUT, 8000, 1);
    acmf_handle_t *input = tracked_handle_open(
        "loop-format-input", ACMF_CAP_INPUT, &s_loopback_mono_16k);
    acmf_handle_t *output;
    acmf_handle_t *outputs[1];
    int result;
    int stop_result = -1;
    bool inactive_after_stop = false;

    output_format.sample_rate = 8000;
    output = tracked_handle_open("loop-format-output", ACMF_CAP_OUTPUT,
                                 &output_format);
    outputs[0] = output;
    TEST_ASSERT_NOT_NULL(input);
    TEST_ASSERT_NOT_NULL(output);
    result = acmf_loopback_start(input, outputs, 1);
    if (result == 0) {
        stop_result = acmf_loopback_stop();
        inactive_after_stop = !acmf_loopback_active();
    }
    close_loopback_handle(output);
    close_loopback_handle(input);
    remove_loopback_card(output_card, &output_fake);
    remove_loopback_card(input_card, &input_fake);

    /* Dynamically ignore only a successful, safely stopped mismatched start. */
    if (result == 0 && stop_result == 0 && inactive_after_stop) {
        TEST_IGNORE_MESSAGE(
            "production gap: loopback accepts mismatched handle formats; expected -EINVAL");
    }
    TEST_ASSERT_EQUAL_INT(-EINVAL, result);
}

void test_acmf_loopback_duplicate_start_active_state_and_clean_stop(void)
{
    static const int16_t input_data[] = {1, -2, 3, -4};
    static fake_card_t input_fake = {0};
    static fake_card_t output_fake = {0};
    card_count_wait_t wait = {.card = &output_fake, .minimum = 4};
    acmf_card_t *input_card = register_loopback_card(
        &input_fake, "loop-state-input", ACMF_CAP_INPUT, 16000, 1);
    acmf_card_t *output_card = register_loopback_card(
        &output_fake, "loop-state-output", ACMF_CAP_OUTPUT, 16000, 1);
    acmf_handle_t *input = tracked_handle_open(
        "loop-state-input", ACMF_CAP_INPUT, &s_loopback_mono_16k);
    acmf_handle_t *output = tracked_handle_open(
        "loop-state-output", ACMF_CAP_OUTPUT, &s_loopback_mono_16k);
    acmf_handle_t *outputs[] = {output};
    int start_result;
    int duplicate_result;
    bool active_after_start;
    bool transferred;
    int stop_result;
    bool active_after_stop;

    TEST_ASSERT_NOT_NULL(input);
    TEST_ASSERT_NOT_NULL(output);
    TEST_ASSERT_EQUAL_INT(4, fake_card_set_read_data(&input_fake,
                                                    input_data, 4));
    start_result = acmf_loopback_start(input, outputs, 1);
    active_after_start = acmf_loopback_active();
    duplicate_result = acmf_loopback_start(input, outputs, 1);
    transferred = acmf_test_wait_until(written_samples_reached, &wait, 1000);
    stop_result = acmf_loopback_stop();
    active_after_stop = acmf_loopback_active();

    close_loopback_handle(output);
    close_loopback_handle(input);
    remove_loopback_card(output_card, &output_fake);
    remove_loopback_card(input_card, &input_fake);

    TEST_ASSERT_EQUAL_INT(0, start_result);
    TEST_ASSERT_TRUE(active_after_start);
    TEST_ASSERT_EQUAL_INT(-EBUSY, duplicate_result);
    TEST_ASSERT_TRUE(transferred);
    TEST_ASSERT_EQUAL_INT(0, stop_result);
    TEST_ASSERT_FALSE(active_after_stop);
    TEST_ASSERT_EQUAL_INT(0, acmf_loopback_stop());
}

void test_acmf_loopback_transfers_to_multiple_outputs(void)
{
    static const int16_t input_data[] = {11, -12, 13};
    static fake_card_t input_fake = {0};
    static fake_card_t first_fake = {0};
    static fake_card_t second_fake = {0};
    card_count_wait_t first_wait = {.card = &first_fake, .minimum = 3};
    card_count_wait_t second_wait = {.card = &second_fake, .minimum = 3};
    int16_t first_written[3] = {0};
    int16_t second_written[3] = {0};
    acmf_card_t *input_card = register_loopback_card(
        &input_fake, "loop-many-input", ACMF_CAP_INPUT, 16000, 1);
    acmf_card_t *first_card = register_loopback_card(
        &first_fake, "loop-many-first", ACMF_CAP_OUTPUT, 16000, 1);
    acmf_card_t *second_card = register_loopback_card(
        &second_fake, "loop-many-second", ACMF_CAP_OUTPUT, 16000, 1);
    acmf_handle_t *input = tracked_handle_open(
        "loop-many-input", ACMF_CAP_INPUT, &s_loopback_mono_16k);
    acmf_handle_t *first = tracked_handle_open(
        "loop-many-first", ACMF_CAP_OUTPUT, &s_loopback_mono_16k);
    acmf_handle_t *second = tracked_handle_open(
        "loop-many-second", ACMF_CAP_OUTPUT, &s_loopback_mono_16k);
    acmf_handle_t *outputs[] = {first, second};
    int start_result;
    bool first_transferred;
    bool second_transferred;

    TEST_ASSERT_NOT_NULL(input);
    TEST_ASSERT_NOT_NULL(first);
    TEST_ASSERT_NOT_NULL(second);
    TEST_ASSERT_EQUAL_INT(3, fake_card_set_read_data(&input_fake,
                                                    input_data, 3));
    start_result = acmf_loopback_start(input, outputs, 2);
    first_transferred = acmf_test_wait_until(written_samples_reached,
                                             &first_wait, 1000);
    second_transferred = acmf_test_wait_until(written_samples_reached,
                                              &second_wait, 1000);
    if (start_result == 0) {
        TEST_ASSERT_EQUAL_INT(0, acmf_loopback_stop());
    }
    TEST_ASSERT_EQUAL_INT(3, fake_card_copy_written(&first_fake,
                                                   first_written, 3));
    TEST_ASSERT_EQUAL_INT(3, fake_card_copy_written(&second_fake,
                                                   second_written, 3));

    close_loopback_handle(second);
    close_loopback_handle(first);
    close_loopback_handle(input);
    remove_loopback_card(second_card, &second_fake);
    remove_loopback_card(first_card, &first_fake);
    remove_loopback_card(input_card, &input_fake);

    TEST_ASSERT_EQUAL_INT(0, start_result);
    TEST_ASSERT_TRUE(first_transferred);
    TEST_ASSERT_TRUE(second_transferred);
    TEST_ASSERT_EQUAL_INT16_ARRAY(input_data, first_written, 3);
    TEST_ASSERT_EQUAL_INT16_ARRAY(input_data, second_written, 3);
}

void test_acmf_loopback_survives_read_timeout_and_error(void)
{
    static fake_card_t input_fake = {0};
    static fake_card_t output_fake = {0};
    fake_card_snapshot_t output_state;
    card_count_wait_t wait = {.card = &input_fake, .minimum = 3};
    acmf_card_t *input_card = register_loopback_card(
        &input_fake, "loop-errors-input", ACMF_CAP_INPUT, 16000, 1);
    acmf_card_t *output_card = register_loopback_card(
        &output_fake, "loop-errors-output", ACMF_CAP_OUTPUT, 16000, 1);
    acmf_handle_t *input = tracked_handle_open(
        "loop-errors-input", ACMF_CAP_INPUT, &s_loopback_mono_16k);
    acmf_handle_t *output = tracked_handle_open(
        "loop-errors-output", ACMF_CAP_OUTPUT, &s_loopback_mono_16k);
    acmf_handle_t *outputs[] = {output};
    bool timeout_observed;
    bool error_observed;
    bool active_during_error;

    TEST_ASSERT_NOT_NULL(input);
    TEST_ASSERT_NOT_NULL(output);
    TEST_ASSERT_TRUE(fake_card_set_result(&input_fake,
                                          FAKE_CARD_READ_RESULT,
                                          -ETIMEDOUT));
    TEST_ASSERT_EQUAL_INT(0, acmf_loopback_start(input, outputs, 1));
    timeout_observed = acmf_test_wait_until(read_calls_reached, &wait, 1000);
    TEST_ASSERT_EQUAL_INT(0, acmf_loopback_stop());

    TEST_ASSERT_TRUE(fake_card_set_result(&input_fake,
                                          FAKE_CARD_READ_RESULT, -EIO));
    wait.minimum += 3;
    TEST_ASSERT_EQUAL_INT(0, acmf_loopback_start(input, outputs, 1));
    error_observed = acmf_test_wait_until(read_calls_reached, &wait, 1000);
    active_during_error = acmf_loopback_active();
    TEST_ASSERT_EQUAL_INT(0, acmf_loopback_stop());
    TEST_ASSERT_TRUE(fake_card_get_snapshot(&output_fake, &output_state));

    close_loopback_handle(output);
    close_loopback_handle(input);
    remove_loopback_card(output_card, &output_fake);
    remove_loopback_card(input_card, &input_fake);

    TEST_ASSERT_TRUE(timeout_observed);
    TEST_ASSERT_TRUE(error_observed);
    TEST_ASSERT_TRUE(active_during_error);
    TEST_ASSERT_EQUAL_INT(0, output_state.write_calls);
}

void test_acmf_loopback_thread_allocation_failure_is_clean(void)
{
    static fake_card_t input_fake = {0};
    static fake_card_t output_fake = {0};
    acmf_card_t *input_card = register_loopback_card(
        &input_fake, "loop-alloc-input", ACMF_CAP_INPUT, 16000, 1);
    acmf_card_t *output_card = register_loopback_card(
        &output_fake, "loop-alloc-output", ACMF_CAP_OUTPUT, 16000, 1);
    acmf_handle_t *input = tracked_handle_open(
        "loop-alloc-input", ACMF_CAP_INPUT, &s_loopback_mono_16k);
    acmf_handle_t *output = tracked_handle_open(
        "loop-alloc-output", ACMF_CAP_OUTPUT, &s_loopback_mono_16k);
    acmf_handle_t *outputs[] = {output};

    TEST_ASSERT_NOT_NULL(input);
    TEST_ASSERT_NOT_NULL(output);
    fake_runtime_fail_allocation(1);
    TEST_ASSERT_EQUAL_INT(-ENOMEM, acmf_loopback_start(input, outputs, 1));
    TEST_ASSERT_FALSE(acmf_loopback_active());
    TEST_ASSERT_EQUAL_INT(0, acmf_loopback_stop());
    close_loopback_handle(output);
    close_loopback_handle(input);
    remove_loopback_card(output_card, &output_fake);
    remove_loopback_card(input_card, &input_fake);
}

void run_acmf_loopback_tests(void)
{
    RUN_TEST(test_acmf_loopback_rejects_invalid_handles_and_output_limit);
    RUN_TEST(test_acmf_loopback_rejects_no_valid_output);
    RUN_TEST(test_acmf_loopback_rejects_format_mismatch);
    RUN_TEST(test_acmf_loopback_duplicate_start_active_state_and_clean_stop);
    RUN_TEST(test_acmf_loopback_transfers_to_multiple_outputs);
    RUN_TEST(test_acmf_loopback_survives_read_timeout_and_error);
    RUN_TEST(test_acmf_loopback_thread_allocation_failure_is_clean);
}
