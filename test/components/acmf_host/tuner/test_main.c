#include "acmf_test_support.h"
#include "fake_acomp_tuner.h"
#include "fake_freertos.h"
#include "fake_runtime.h"
#include "unity.h"
#include "test_tuner_support.h"

#include <string.h>

void test_fake_runtime_cleanup(void);
void test_fake_runtime_reap_finished_tasks(void);
void test_fake_task_create_external_delete_and_self_delete(void);
void test_fake_task_delete_wait_is_cancel_safe(void);
void test_fake_task_reap_and_delete_are_serialized(void);
void test_fake_task_delay_advances_virtual_time(void);
void test_fake_semaphore_waiter_wakes_and_timeouts(void);
void test_fake_counting_semaphore_and_mutex(void);
void test_fake_stream_buffer_wrap_partial_reset_and_bytes(void);
void test_fake_stream_buffer_blocked_receiver_wakes(void);
void test_fake_acomp_callback_and_ordered_control_calls(void);
void test_fake_acomp_results_are_independent_and_arguments_are_snapshotted(void);
void test_fake_acomp_tx_allocation_and_submission(void);
void test_fake_acomp_rx_release_is_exactly_once(void);
void run_tuner_persistent_param_tests(void);

void setUp(void)
{
    acmf_test_reset();
    fake_freertos_reset();
    fake_acomp_tuner_reset();
    tuner_test_reset_fakes();
}

void tearDown(void)
{
    bool production_clean = true;

    if (strncmp(Unity.CurrentTestName, "test_tuner_", 11U) == 0) {
        production_clean = tuner_test_shutdown_production() &&
                           tuner_test_runtime_model_is_clean();
    }
    test_fake_runtime_reap_finished_tasks();
    const bool clean_before_fallback = fake_runtime_is_clean();

    test_fake_runtime_cleanup();
    acmf_test_assert_clean();
    TEST_ASSERT_TRUE_MESSAGE(clean_before_fallback,
                             "test leaked fake runtime resources before fallback cleanup");
    TEST_ASSERT_TRUE_MESSAGE(production_clean,
                             "tuner production cleanup left callbacks or resources");
}

int main(void)
{
    fake_runtime_capture_baseline();
    UNITY_BEGIN();
    run_tuner_policy_tests();
    RUN_TEST(test_fake_task_create_external_delete_and_self_delete);
    RUN_TEST(test_fake_task_delete_wait_is_cancel_safe);
    RUN_TEST(test_fake_task_reap_and_delete_are_serialized);
    RUN_TEST(test_fake_task_delay_advances_virtual_time);
    RUN_TEST(test_fake_semaphore_waiter_wakes_and_timeouts);
    RUN_TEST(test_fake_counting_semaphore_and_mutex);
    RUN_TEST(test_fake_stream_buffer_wrap_partial_reset_and_bytes);
    RUN_TEST(test_fake_stream_buffer_blocked_receiver_wakes);
    RUN_TEST(test_fake_acomp_callback_and_ordered_control_calls);
    RUN_TEST(test_fake_acomp_results_are_independent_and_arguments_are_snapshotted);
    RUN_TEST(test_fake_acomp_tx_allocation_and_submission);
    RUN_TEST(test_fake_acomp_rx_release_is_exactly_once);
    run_tuner_lifecycle_tests();
    run_tuner_stream_tests();
    run_tuner_failure_tests();
    /* Parameter overrides intentionally survive deinit. Keep this runner last:
     * its final test establishes the process-global last-value contract. */
    run_tuner_persistent_param_tests();
    return UNITY_END();
}
