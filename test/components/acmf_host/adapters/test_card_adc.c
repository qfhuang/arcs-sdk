#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

#include "acmf.h"
#include "fake_runtime.h"
#include "lisa_audio.h"
#include "lisa_device.h"
#include "unity.h"

acmf_card_t *acmf_card_adc_stereo_init(void);
acmf_card_t *acmf_adapter_track_card(acmf_card_t *card);
acmf_handle_t *acmf_adapter_track_handle(acmf_handle_t *handle);
int acmf_adapter_close_handle(acmf_handle_t *handle);
bool acmf_adapter_drain_audio_callbacks(unsigned int total_budget_ms);

#define ADC_RING_CAPACITY 4095

typedef struct {
    int calls;
    int mic_samples;
    int echo_samples;
    int16_t mic[8];
    int16_t echo[8];
} adc_capture_t;

static adc_capture_t s_capture;
static int16_t s_large_input[5000];
static int16_t s_large_output[5000];

typedef struct {
    pthread_mutex_t mutex;
    pthread_cond_t cond;
    bool entered;
    bool release;
    int wait_result;
} adc_callback_blocker_t;

static adc_callback_blocker_t s_blocker = {
    .mutex = PTHREAD_MUTEX_INITIALIZER,
    .cond = PTHREAD_COND_INITIALIZER,
};
static pthread_t s_delivery_thread;
static bool s_delivery_thread_started;
static bool s_delivery_result;
static const int16_t s_delivery_sample = 17;

static const acmf_config_t s_adc_format = {16000, 1, 16};

static acmf_handle_t *open_adc(acmf_card_t *card, bool stereo)
{
    TEST_ASSERT_NOT_NULL(acmf_adapter_track_card(card));
    return acmf_adapter_track_handle(acmf_handle_open(
        "adc", ACMF_CAP_INPUT, stereo ? &(acmf_config_t){16000, 2, 16} :
                                        &s_adc_format));
}

static bool deadline_after(struct timespec *deadline, unsigned int timeout_ms)
{
    if (clock_gettime(CLOCK_REALTIME, deadline) != 0) {
        return false;
    }
    deadline->tv_sec += (time_t)(timeout_ms / 1000U);
    deadline->tv_nsec += (long)(timeout_ms % 1000U) * 1000000L;
    if (deadline->tv_nsec >= 1000000000L) {
        deadline->tv_sec++;
        deadline->tv_nsec -= 1000000000L;
    }
    return true;
}

static void blocking_capture(const acmf_capture_event_t *event, void *arg)
{
    adc_callback_blocker_t *blocker = arg;
    struct timespec deadline;
    int result = deadline_after(&deadline, 5000) ? 0 : EINVAL;

    (void)event;
    pthread_mutex_lock(&blocker->mutex);
    blocker->entered = true;
    pthread_cond_broadcast(&blocker->cond);
    while (!blocker->release && result == 0) {
        result = pthread_cond_timedwait(&blocker->cond, &blocker->mutex,
                                        &deadline);
    }
    blocker->wait_result = result;
    pthread_mutex_unlock(&blocker->mutex);
}

static void *deliver_blocked_audio(void *arg)
{
    (void)arg;
    s_delivery_result = fake_lisa_audio_deliver(&s_delivery_sample, 1,
                                                NULL, 0);
    return NULL;
}

static bool wait_for_blocking_capture(unsigned int timeout_ms)
{
    struct timespec deadline;
    int result = deadline_after(&deadline, timeout_ms) ? 0 : EINVAL;

    pthread_mutex_lock(&s_blocker.mutex);
    while (!s_blocker.entered && result == 0) {
        result = pthread_cond_timedwait(&s_blocker.cond, &s_blocker.mutex,
                                        &deadline);
    }
    bool entered = s_blocker.entered;
    pthread_mutex_unlock(&s_blocker.mutex);
    return entered;
}

static void reset_blocking_capture(void)
{
    pthread_mutex_lock(&s_blocker.mutex);
    s_blocker.entered = false;
    s_blocker.release = false;
    s_blocker.wait_result = 0;
    pthread_mutex_unlock(&s_blocker.mutex);
    s_delivery_result = false;
}

int card_adc_test_cleanup_concurrency(void)
{
    int errors = 0;

    pthread_mutex_lock(&s_blocker.mutex);
    s_blocker.release = true;
    pthread_cond_broadcast(&s_blocker.cond);
    pthread_mutex_unlock(&s_blocker.mutex);
    if (s_delivery_thread_started) {
        if (pthread_join(s_delivery_thread, NULL) != 0) {
            errors++;
        } else {
            s_delivery_thread_started = false;
        }
    }
    return errors;
}

void test_fake_lisa_device_readiness_contract_is_independent_of_adc(void)
{
    fake_lisa_device_snapshot_t snapshot;
    lisa_device_t *first;
    lisa_device_t *second;

    fake_lisa_device_set_audio(true, false);
    first = lisa_device_get("audio0");
    second = lisa_device_get("audio0");
    TEST_ASSERT_NOT_NULL(first);
    TEST_ASSERT_EQUAL_PTR(first, second);
    TEST_ASSERT_FALSE(lisa_device_ready(first));
    fake_lisa_device_get_snapshot(&snapshot);
    TEST_ASSERT_EQUAL_UINT(2, snapshot.get_calls);
    TEST_ASSERT_EQUAL_UINT(1, snapshot.ready_calls);

    fake_lisa_device_set_audio(true, true);
    TEST_ASSERT_TRUE(lisa_device_ready(first));
    fake_lisa_device_get_snapshot(&snapshot);
    TEST_ASSERT_EQUAL_UINT(2, snapshot.ready_calls);

    fake_lisa_device_reset();
    fake_lisa_device_get_snapshot(&snapshot);
    TEST_ASSERT_TRUE(snapshot.audio_present);
    TEST_ASSERT_TRUE(snapshot.audio_ready);
    TEST_ASSERT_EQUAL_UINT(0, snapshot.get_calls);
    TEST_ASSERT_EQUAL_UINT(0, snapshot.ready_calls);
}

void test_card_adc_missing_device_fails_open(void)
{
    fake_lisa_device_set_audio(false, false);
    TEST_ASSERT_NULL(open_adc(acmf_card_adc_init(), false));
}

void test_card_adc_ring_allocation_failure_is_clean(void)
{
    fake_runtime_fail_allocation(1);
    TEST_ASSERT_NULL(open_adc(acmf_card_adc_init(), false));
}

void test_card_adc_mutex_allocation_failures_are_clean(void)
{
    fake_runtime_fail_allocation(2);
    TEST_ASSERT_NULL(open_adc(acmf_card_adc_init(), false));
}

void test_card_adc_mutex_backend_allocation_failure_is_clean(void)
{
    fake_runtime_fail_allocation(3);
    TEST_ASSERT_NULL(open_adc(acmf_card_adc_init(), false));
}

void test_card_adc_callback_registration_failure_is_clean(void)
{
    fake_lisa_audio_set_register_result(-EIO);
    TEST_ASSERT_NULL(open_adc(acmf_card_adc_init(), false));
}

void test_card_adc_reads_callback_data_and_forwards_capture(void)
{
    const int16_t input[] = {1, -2, 3};
    int16_t output[3] = {0};
    acmf_handle_t *handle = open_adc(acmf_card_adc_init(), false);

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_TRUE(fake_lisa_audio_deliver(input, 3, NULL, 0));
    TEST_ASSERT_EQUAL_INT(3, acmf_handle_read(handle, output, 3, 0));
    TEST_ASSERT_EQUAL_INT16_ARRAY(input, output, 3);
}

void test_card_adc_empty_read_honors_empty_ring_semantics(void)
{
    int16_t output = 123;
    acmf_handle_t *handle = open_adc(acmf_card_adc_init(), false);

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_read(handle, &output, 1, 7));
    TEST_ASSERT_EQUAL_INT16(123, output);
}

void test_card_adc_ring_wrap_preserves_sample_order(void)
{
    acmf_handle_t *handle = open_adc(acmf_card_adc_init(), false);

    TEST_ASSERT_NOT_NULL(handle);
    for (int i = 0; i < 3000; ++i) {
        s_large_input[i] = (int16_t)i;
    }
    TEST_ASSERT_TRUE(fake_lisa_audio_deliver(s_large_input, 3000, NULL, 0));
    TEST_ASSERT_EQUAL_INT(2500, acmf_handle_read(handle, s_large_output,
                                                 2500, 0));
    for (int i = 0; i < 2000; ++i) {
        s_large_input[i] = (int16_t)(10000 + i);
    }
    TEST_ASSERT_TRUE(fake_lisa_audio_deliver(s_large_input, 2000, NULL, 0));
    TEST_ASSERT_EQUAL_INT(2500, acmf_handle_read(handle, s_large_output,
                                                 2500, 0));
    for (int i = 0; i < 500; ++i) {
        TEST_ASSERT_EQUAL_INT16((int16_t)(2500 + i), s_large_output[i]);
    }
    for (int i = 0; i < 2000; ++i) {
        TEST_ASSERT_EQUAL_INT16((int16_t)(10000 + i),
                                s_large_output[500 + i]);
    }
}

void test_card_adc_full_ring_discards_new_samples(void)
{
    acmf_handle_t *handle = open_adc(acmf_card_adc_init(), false);

    TEST_ASSERT_NOT_NULL(handle);
    for (int i = 0; i < 5000; ++i) {
        s_large_input[i] = (int16_t)(i - 2500);
    }
    TEST_ASSERT_TRUE(fake_lisa_audio_deliver(s_large_input, 5000, NULL, 0));
    TEST_ASSERT_EQUAL_INT(ADC_RING_CAPACITY,
                          acmf_handle_read(handle, s_large_output, 5000, 0));
    TEST_ASSERT_EQUAL_INT16_ARRAY(s_large_input, s_large_output,
                                  ADC_RING_CAPACITY);
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_read(handle, s_large_output, 1, 0));
}

static void capture_audio(const acmf_capture_event_t *event, void *arg)
{
    adc_capture_t *capture = arg;

    capture->calls++;
    capture->mic_samples = event->mic_samples;
    capture->echo_samples = event->echo_samples;
    memcpy(capture->mic, event->mic_data,
           (size_t)event->mic_samples * sizeof(capture->mic[0]));
    memcpy(capture->echo, event->echo_data,
           (size_t)event->echo_samples * sizeof(capture->echo[0]));
}

void test_card_adc_capture_forwards_mic_and_echo(void)
{
    const int16_t mic[] = {2, -3, 4};
    const int16_t echo[] = {8, -9};
    acmf_handle_t *handle = open_adc(acmf_card_adc_init(), false);

    memset(&s_capture, 0, sizeof(s_capture));
    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_capture_register(
                                 handle, capture_audio, &s_capture));
    TEST_ASSERT_TRUE(fake_lisa_audio_deliver(mic, 3, echo, 2));
    TEST_ASSERT_EQUAL_INT(1, s_capture.calls);
    TEST_ASSERT_EQUAL_INT(3, s_capture.mic_samples);
    TEST_ASSERT_EQUAL_INT16_ARRAY(mic, s_capture.mic, 3);
    TEST_ASSERT_EQUAL_INT(2, s_capture.echo_samples);
    TEST_ASSERT_EQUAL_INT16_ARRAY(echo, s_capture.echo, 2);
}

void test_card_adc_isr_keeps_ring_data_and_skips_capture_callback(void)
{
    const int16_t isr_mic[] = {11, -12};
    const int16_t task_mic[] = {21, -22};
    int16_t output[2] = {0};
    acmf_handle_t *handle = open_adc(acmf_card_adc_init(), false);

    memset(&s_capture, 0, sizeof(s_capture));
    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_capture_register(
                                 handle, capture_audio, &s_capture));

    fake_runtime_set_inside_interrupt(true);
    TEST_ASSERT_TRUE(fake_lisa_audio_deliver(isr_mic, 2, NULL, 0));
    TEST_ASSERT_EQUAL_INT(0, s_capture.calls);
    TEST_ASSERT_EQUAL_INT(2, acmf_handle_read(handle, output, 2, 0));
    TEST_ASSERT_EQUAL_INT16_ARRAY(isr_mic, output, 2);

    fake_runtime_set_inside_interrupt(false);
    TEST_ASSERT_TRUE(fake_lisa_audio_deliver(task_mic, 2, NULL, 0));
    TEST_ASSERT_EQUAL_INT(1, s_capture.calls);
    TEST_ASSERT_EQUAL_INT16_ARRAY(task_mic, s_capture.mic, 2);
}

void test_card_adc_drain_waits_for_inflight_capture_before_close(void)
{
    fake_lisa_audio_snapshot_t snapshot;
    acmf_handle_t *handle = open_adc(acmf_card_adc_init(), false);

    TEST_ASSERT_NOT_NULL(handle);
    reset_blocking_capture();
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_capture_register(
                                 handle, blocking_capture, &s_blocker));
    TEST_ASSERT_EQUAL_INT(0, pthread_create(&s_delivery_thread, NULL,
                                            deliver_blocked_audio, NULL));
    s_delivery_thread_started = true;
    TEST_ASSERT_TRUE(wait_for_blocking_capture(1000));

    TEST_ASSERT_FALSE(acmf_adapter_drain_audio_callbacks(25));
    fake_lisa_audio_get_snapshot(&snapshot);
    TEST_ASSERT_FALSE(snapshot.callback_registered);
    TEST_ASSERT_EQUAL_UINT(0, snapshot.unregister_calls);

    TEST_ASSERT_EQUAL_INT(0, card_adc_test_cleanup_concurrency());
    TEST_ASSERT_TRUE(s_delivery_result);
    TEST_ASSERT_EQUAL_INT(0, s_blocker.wait_result);
    TEST_ASSERT_TRUE(acmf_adapter_drain_audio_callbacks(1000));
    TEST_ASSERT_EQUAL_INT(0, acmf_adapter_close_handle(handle));
    fake_lisa_audio_get_snapshot(&snapshot);
    TEST_ASSERT_EQUAL_UINT(1, snapshot.unregister_calls);
}

void test_card_adc_reports_fixed_hw_format_and_rejects_bad_io(void)
{
    int16_t sample = 0;
    acmf_hw_config_t config = {0};
    acmf_handle_t *handle = open_adc(acmf_card_adc_init(), false);

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_get_hw_config(handle, &config));
    TEST_ASSERT_EQUAL_UINT32(16000, config.sample_rate);
    TEST_ASSERT_EQUAL_UINT8(1, config.channels);
    TEST_ASSERT_EQUAL_UINT8(16, config.bits_per_sample);
    TEST_ASSERT_EQUAL_INT(-EINVAL, acmf_handle_read(handle, NULL, 1, 0));
    TEST_ASSERT_EQUAL_INT(-EINVAL, acmf_handle_read(handle, &sample, 0, 0));
    TEST_ASSERT_EQUAL_INT(-ENOTSUP,
                          acmf_handle_set_hw_config(handle, &config));
}

void test_card_adc_close_unregisters_callback_and_releases_ring(void)
{
    fake_lisa_audio_snapshot_t snapshot;
    acmf_handle_t *handle = open_adc(acmf_card_adc_init(), false);

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(0, acmf_adapter_close_handle(handle));
    fake_lisa_audio_get_snapshot(&snapshot);
    TEST_ASSERT_EQUAL_UINT(1, snapshot.register_calls);
    TEST_ASSERT_EQUAL_UINT(1, snapshot.unregister_calls);
    TEST_ASSERT_FALSE(snapshot.callback_registered);
    TEST_ASSERT_FALSE(fake_lisa_audio_deliver(NULL, 0, NULL, 0));
}

void test_card_adc_stereo_extracts_first_channel(void)
{
    const int16_t input[] = {1, 101, 2, 102, 3, 103};
    const int16_t expected[] = {1, 2, 3};
    int16_t output[3] = {0};
    acmf_handle_t *handle = open_adc(acmf_card_adc_stereo_init(), true);

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_TRUE(fake_lisa_audio_deliver(input, 6, NULL, 0));
    TEST_ASSERT_EQUAL_INT(3, acmf_handle_read(handle, output, 3, 0));
    TEST_ASSERT_EQUAL_INT16_ARRAY(expected, output, 3);
}

void run_card_adc_tests(void)
{
    RUN_TEST(test_fake_lisa_device_readiness_contract_is_independent_of_adc);
    RUN_TEST(test_card_adc_missing_device_fails_open);
    RUN_TEST(test_card_adc_ring_allocation_failure_is_clean);
    RUN_TEST(test_card_adc_mutex_allocation_failures_are_clean);
    RUN_TEST(test_card_adc_mutex_backend_allocation_failure_is_clean);
    RUN_TEST(test_card_adc_callback_registration_failure_is_clean);
    RUN_TEST(test_card_adc_reads_callback_data_and_forwards_capture);
    RUN_TEST(test_card_adc_empty_read_honors_empty_ring_semantics);
    RUN_TEST(test_card_adc_ring_wrap_preserves_sample_order);
    RUN_TEST(test_card_adc_full_ring_discards_new_samples);
    RUN_TEST(test_card_adc_capture_forwards_mic_and_echo);
    RUN_TEST(test_card_adc_isr_keeps_ring_data_and_skips_capture_callback);
    RUN_TEST(test_card_adc_drain_waits_for_inflight_capture_before_close);
    RUN_TEST(test_card_adc_reports_fixed_hw_format_and_rejects_bad_io);
    RUN_TEST(test_card_adc_close_unregisters_callback_and_releases_ring);
    RUN_TEST(test_card_adc_stereo_extracts_first_channel);
}
