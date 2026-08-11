#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "tunner/tunner_audio_output_policy.h"
#include "unity.h"

typedef struct {
    size_t buffered;
    bool started;
    size_t prebuffer;
    bool forced;
    size_t expected;
} flush_case_t;

void test_tuner_policy_buffer_samples_cover_16_ms_at_supported_rates(void)
{
    TEST_ASSERT_EQUAL_UINT16(128U, tunner_audio_buffer_samples(8000U, 16U));
    TEST_ASSERT_EQUAL_UINT16(256U, tunner_audio_buffer_samples(16000U, 16U));
    TEST_ASSERT_EQUAL_UINT16(384U, tunner_audio_buffer_samples(24000U, 16U));
    TEST_ASSERT_EQUAL_UINT16(512U, tunner_audio_buffer_samples(32000U, 16U));
    TEST_ASSERT_EQUAL_UINT16(768U, tunner_audio_buffer_samples(48000U, 16U));
    TEST_ASSERT_EQUAL_UINT16(1U, tunner_audio_buffer_samples(0U, 16U));
    TEST_ASSERT_EQUAL_UINT16(UINT16_MAX,
                             tunner_audio_buffer_samples(UINT32_MAX, 1000U));
}

void test_tuner_policy_max_buffer_duration_fits_flush_chunk_at_48k(void)
{
    uint32_t buffer_bytes =
        (uint32_t)tunner_audio_buffer_samples(48000U, 20U) * sizeof(int16_t);

    TEST_ASSERT_EQUAL_UINT32(1920U, buffer_bytes);
    TEST_ASSERT_LESS_OR_EQUAL_UINT32(2048U, buffer_bytes);
}

void test_tuner_policy_prebuffer_started_and_forced_boundaries(void)
{
    static const flush_case_t cases[] = {
        {0U, false, 4096U, false, 0U},
        {4095U, false, 4096U, false, 0U},
        {4096U, false, 4096U, false, 4096U},
        {1U, true, 4096U, false, 1U},
        {1U, false, 4096U, true, 1U},
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        TEST_ASSERT_EQUAL_UINT64(
            cases[i].expected,
            tunner_audio_output_flush_bytes(cases[i].buffered,
                                            cases[i].started,
                                            cases[i].prebuffer,
                                            cases[i].forced));
    }
}

void test_tuner_policy_budget_quantum_and_flush_all_boundaries(void)
{
    TEST_ASSERT_EQUAL_UINT64(0U,
        tunner_audio_output_flush_budget_bytes(4095U, false, 4096U,
                                               2048U, 1024U, false, false));
    TEST_ASSERT_EQUAL_UINT64(2048U,
        tunner_audio_output_flush_budget_bytes(4096U, false, 4096U,
                                               2048U, 1024U, false, false));
    TEST_ASSERT_EQUAL_UINT64(1024U,
        tunner_audio_output_flush_budget_bytes(2047U, true, 4096U,
                                               2048U, 1024U, false, false));
    TEST_ASSERT_EQUAL_UINT64(4097U,
        tunner_audio_output_flush_budget_bytes(4097U, false, 4096U,
                                               2048U, 1024U, false, true));
    TEST_ASSERT_EQUAL_UINT64(3072U,
        tunner_audio_output_flush_budget_bytes(3073U, true, 4096U,
                                               0U, 1024U, false, false));
}

void test_tuner_policy_stall_boundary_and_pending_suppression(void)
{
    TEST_ASSERT_FALSE(tunner_audio_should_bypass_stall(true, true, false,
                                                       500U, 500U));
    TEST_ASSERT_TRUE(tunner_audio_should_bypass_stall(true, true, false,
                                                      501U, 500U));
    TEST_ASSERT_FALSE(tunner_audio_should_bypass_stall(false, true, false,
                                                       501U, 500U));
    TEST_ASSERT_FALSE(tunner_audio_should_bypass_stall(true, false, false,
                                                       501U, 500U));
    TEST_ASSERT_FALSE(tunner_audio_should_bypass_stall(true, true, true,
                                                       UINT32_MAX, 500U));
}

void test_tuner_policy_seek_fade_gain_is_clamped_and_monotonic(void)
{
    int8_t previous = -12;

    TEST_ASSERT_EQUAL_INT8(-12,
        tunner_audio_fade_gain_db(-12, -113, 0U, 10U));
    for (uint32_t step = 1U; step <= 10U; ++step) {
        int8_t gain = tunner_audio_fade_gain_db(-12, -113, step, 10U);

        TEST_ASSERT_LESS_THAN_INT8(previous, gain);
        previous = gain;
    }
    TEST_ASSERT_EQUAL_INT8(-113, previous);
    TEST_ASSERT_EQUAL_INT8(-113,
        tunner_audio_fade_gain_db(-12, -113, 11U, 10U));
    TEST_ASSERT_EQUAL_INT8(-113,
        tunner_audio_fade_gain_db(-12, -113, 0U, 0U));
}

void test_tuner_policy_seek_fade_in_gain_is_monotonic_and_exact(void)
{
    int8_t previous = -113;

    TEST_ASSERT_EQUAL_INT8(-113,
        tunner_audio_fade_gain_db(-113, -12, 0U, 10U));
    for (uint32_t step = 1U; step <= 10U; ++step) {
        int8_t gain = tunner_audio_fade_gain_db(-113, -12, step, 10U);

        TEST_ASSERT_GREATER_THAN_INT8(previous, gain);
        previous = gain;
    }
    TEST_ASSERT_EQUAL_INT8(-12, previous);
}

void run_tuner_policy_tests(void)
{
    RUN_TEST(test_tuner_policy_buffer_samples_cover_16_ms_at_supported_rates);
    RUN_TEST(test_tuner_policy_max_buffer_duration_fits_flush_chunk_at_48k);
    RUN_TEST(test_tuner_policy_prebuffer_started_and_forced_boundaries);
    RUN_TEST(test_tuner_policy_budget_quantum_and_flush_all_boundaries);
    RUN_TEST(test_tuner_policy_stall_boundary_and_pending_suppression);
    RUN_TEST(test_tuner_policy_seek_fade_gain_is_clamped_and_monotonic);
    RUN_TEST(test_tuner_policy_seek_fade_in_gain_is_monotonic_and_exact);
}
