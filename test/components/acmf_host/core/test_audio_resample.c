#include <stdint.h>

#include "audio_resample.h"
#include "fake_runtime.h"
#include "unity.h"

#define GUARD_HEAD ((int16_t)0x1357)
#define GUARD_TAIL ((int16_t)0x2468)

typedef struct {
    int16_t head;
    int16_t data[17];
} guarded_output_t;

static guarded_output_t guarded_output(int capacity)
{
    guarded_output_t output = {
        .head = GUARD_HEAD,
    };
    output.data[capacity] = GUARD_TAIL;
    return output;
}

static void assert_guards(const guarded_output_t *output, int capacity)
{
    TEST_ASSERT_EQUAL_INT16(GUARD_HEAD, output->head);
    TEST_ASSERT_EQUAL_INT16(GUARD_TAIL, output->data[capacity]);
}

void test_resampler_rejects_zero_rates(void)
{
    TEST_ASSERT_NULL(audio_resample_create(0, 16000));
    TEST_ASSERT_NULL(audio_resample_create(16000, 0));
}

void test_resampler_reports_allocation_failure(void)
{
    fake_runtime_fail_allocation(1);
    TEST_ASSERT_NULL(audio_resample_create(16000, 8000));
}

void test_resampler_equal_rate_copies_and_truncates(void)
{
    static const int16_t input[] = {11, -22, 33, -44};
    static const int16_t expected[] = {11, -22, 33};
    guarded_output_t output = guarded_output(3);
    audio_resampler_t *rs = audio_resample_create(16000, 16000);

    TEST_ASSERT_NOT_NULL(rs);
    TEST_ASSERT_EQUAL_INT(4, audio_resample_get_out_samples(rs, 4));
    TEST_ASSERT_EQUAL_INT(3, audio_resample_process(rs, input, 4,
                                                   output.data, 3));
    TEST_ASSERT_EQUAL_INT16_ARRAY(expected, output.data, 3);
    assert_guards(&output, 3);
    audio_resample_destroy(rs);
}

void test_resampler_upsample_repeats_samples(void)
{
    static const int16_t input[] = {3, -5, 9};
    static const int16_t expected[] = {3, 3, -5, -5, 9, 9};
    guarded_output_t output = guarded_output(6);
    audio_resampler_t *rs = audio_resample_create(8000, 16000);

    TEST_ASSERT_NOT_NULL(rs);
    TEST_ASSERT_EQUAL_INT(6, audio_resample_get_out_samples(rs, 3));
    TEST_ASSERT_EQUAL_INT(6, audio_resample_process(rs, input, 3,
                                                   output.data, 6));
    TEST_ASSERT_EQUAL_INT16_ARRAY(expected, output.data, 6);
    assert_guards(&output, 6);
    audio_resample_destroy(rs);
}

void test_resampler_downsample_averages_samples(void)
{
    static const int16_t input[] = {2, 4, 6, 8, -8, -4};
    static const int16_t expected[] = {3, 7, -6};
    guarded_output_t output = guarded_output(3);
    audio_resampler_t *rs = audio_resample_create(16000, 8000);

    TEST_ASSERT_NOT_NULL(rs);
    TEST_ASSERT_EQUAL_INT(3, audio_resample_get_out_samples(rs, 6));
    TEST_ASSERT_EQUAL_INT(3, audio_resample_process(rs, input, 6,
                                                   output.data, 3));
    TEST_ASSERT_EQUAL_INT16_ARRAY(expected, output.data, 3);
    assert_guards(&output, 3);
    audio_resample_destroy(rs);
}

void test_resampler_downsample_preserves_chunk_state(void)
{
    static const int16_t first[] = {2};
    static const int16_t second[] = {4, 6, 8};
    static const int16_t expected[] = {3, 7};
    guarded_output_t output = guarded_output(2);
    audio_resampler_t *rs = audio_resample_create(16000, 8000);

    TEST_ASSERT_NOT_NULL(rs);
    TEST_ASSERT_EQUAL_INT(0, audio_resample_process(rs, first, 1,
                                                   output.data, 2));
    TEST_ASSERT_EQUAL_INT(2, audio_resample_process(rs, second, 3,
                                                   output.data, 2));
    TEST_ASSERT_EQUAL_INT16_ARRAY(expected, output.data, 2);
    assert_guards(&output, 2);
    audio_resample_destroy(rs);
}

void test_resampler_non_integer_upsample_filters_across_chunks(void)
{
    static const int16_t first[] = {30, 60};
    static const int16_t second[] = {90};
#if defined(CONFIG_ACMF_RESAMPLE_NON_INTEGER_LPF) && CONFIG_ACMF_RESAMPLE_NON_INTEGER_LPF
    static const int16_t expected_first[] = {0, 13, 31};
    static const int16_t expected_second[] = {50, 70};
#else
    static const int16_t expected_first[] = {0, 20, 40};
    static const int16_t expected_second[] = {60, 80};
#endif
    guarded_output_t first_output = guarded_output(3);
    guarded_output_t second_output = guarded_output(2);
    audio_resampler_t *rs = audio_resample_create(2, 3);

    TEST_ASSERT_NOT_NULL(rs);
    TEST_ASSERT_EQUAL_INT(3, audio_resample_process(rs, first, 2,
                                                   first_output.data, 3));
    TEST_ASSERT_EQUAL_INT16_ARRAY(expected_first, first_output.data, 3);
    TEST_ASSERT_EQUAL_INT(2, audio_resample_process(rs, second, 1,
                                                   second_output.data, 2));
    TEST_ASSERT_EQUAL_INT16_ARRAY(expected_second, second_output.data, 2);
    assert_guards(&first_output, 3);
    assert_guards(&second_output, 2);
    audio_resample_destroy(rs);
}

void test_resampler_non_integer_downsample_filters_across_chunks(void)
{
    static const int16_t first[] = {30, 60, 90};
    static const int16_t second[] = {120, 150, 180};
#if defined(CONFIG_ACMF_RESAMPLE_NON_INTEGER_LPF) && CONFIG_ACMF_RESAMPLE_NON_INTEGER_LPF
    static const int16_t expected_first[] = {0, 40};
    static const int16_t expected_second[] = {76, 119};
#else
    static const int16_t expected_first[] = {0, 45};
    static const int16_t expected_second[] = {90, 135};
#endif
    guarded_output_t first_output = guarded_output(2);
    guarded_output_t second_output = guarded_output(2);
    audio_resampler_t *rs = audio_resample_create(3, 2);

    TEST_ASSERT_NOT_NULL(rs);
    TEST_ASSERT_EQUAL_INT(2, audio_resample_process(rs, first, 3, first_output.data, 2));
    TEST_ASSERT_EQUAL_INT16_ARRAY(expected_first, first_output.data, 2);
    TEST_ASSERT_EQUAL_INT(2, audio_resample_process(rs, second, 3, second_output.data, 2));
    TEST_ASSERT_EQUAL_INT16_ARRAY(expected_second, second_output.data, 2);
    assert_guards(&first_output, 2);
    assert_guards(&second_output, 2);
    audio_resample_destroy(rs);
}

void test_resampler_respects_output_guard(void)
{
    static const int16_t input[] = {7, 8};
    static const int16_t expected[] = {7, 7, 7};
    guarded_output_t output = guarded_output(3);
    audio_resampler_t *rs = audio_resample_create(8000, 32000);

    TEST_ASSERT_NOT_NULL(rs);
    TEST_ASSERT_EQUAL_INT(3, audio_resample_process(rs, input, 2,
                                                   output.data, 3));
    TEST_ASSERT_EQUAL_INT16_ARRAY(expected, output.data, 3);
    assert_guards(&output, 3);
    audio_resample_destroy(rs);
}

void test_resampler_rejects_null_buffers(void)
{
    static const int16_t input[] = {1, 2};
    guarded_output_t output = guarded_output(1);
    audio_resampler_t *rs = audio_resample_create(16000, 8000);

    TEST_ASSERT_NOT_NULL(rs);
    TEST_ASSERT_EQUAL_INT(-1, audio_resample_process(NULL, input, 2,
                                                    output.data, 1));
    TEST_ASSERT_EQUAL_INT(-1, audio_resample_process(rs, NULL, 2,
                                                    output.data, 1));
    TEST_ASSERT_EQUAL_INT(-1, audio_resample_process(rs, input, 2, NULL, 1));
    TEST_ASSERT_EQUAL_INT(0, audio_resample_process(rs, input, 0,
                                                   output.data, 1));
    TEST_ASSERT_EQUAL_INT(0, audio_resample_get_out_samples(NULL, 2));
    assert_guards(&output, 1);
    audio_resample_destroy(rs);
}

void test_resampler_destroy_releases_memory(void)
{
    audio_resampler_t *rs = audio_resample_create(44100, 16000);

    TEST_ASSERT_NOT_NULL(rs);
    TEST_ASSERT_TRUE(fake_runtime_is_allocation_tracked(rs));
    audio_resample_destroy(rs);
    TEST_ASSERT_FALSE(fake_runtime_is_allocation_tracked(rs));
    audio_resample_destroy(NULL);
}

void run_audio_resample_tests(void)
{
    RUN_TEST(test_resampler_rejects_zero_rates);
    RUN_TEST(test_resampler_reports_allocation_failure);
    RUN_TEST(test_resampler_equal_rate_copies_and_truncates);
    RUN_TEST(test_resampler_upsample_repeats_samples);
    RUN_TEST(test_resampler_downsample_averages_samples);
    RUN_TEST(test_resampler_downsample_preserves_chunk_state);
    RUN_TEST(test_resampler_non_integer_upsample_filters_across_chunks);
    RUN_TEST(test_resampler_non_integer_downsample_filters_across_chunks);
    RUN_TEST(test_resampler_respects_output_guard);
    RUN_TEST(test_resampler_rejects_null_buffers);
    RUN_TEST(test_resampler_destroy_releases_memory);
}
