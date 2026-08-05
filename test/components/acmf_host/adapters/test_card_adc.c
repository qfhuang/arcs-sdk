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
#include "lisa_mutex.h"
#include "unity.h"

acmf_card_t *acmf_card_adc_stereo_init(void);
acmf_card_t *acmf_card_adc_mic0_init(void);
acmf_card_t *acmf_card_adc_mic1_init(void);
acmf_card_t *acmf_adapter_track_card(acmf_card_t *card);
acmf_handle_t *acmf_adapter_track_handle(acmf_handle_t *handle);
int acmf_adapter_close_handle(acmf_handle_t *handle);
bool acmf_adapter_drain_audio_callbacks(unsigned int total_budget_ms);
int acmf_test_card_open_direct(acmf_card_t *card);
void acmf_test_card_close_direct(acmf_card_t *card);
int acmf_test_card_set_capture_direct(acmf_card_t *card,
                                      acmf_card_capture_cb_t cb, void *ctx);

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
static pthread_t s_close_thread;
static bool s_close_thread_started;
static int s_close_result;
static pthread_t s_reopen_thread;
static bool s_reopen_thread_started;
static acmf_card_t *s_reopen_card;
static int s_reopen_result;
static const int16_t s_delivery_sample = 17;

static const acmf_config_t s_adc_format = {16000, 1, 16};

static acmf_handle_t *open_adc_format(acmf_card_t *card,
                                      const acmf_config_t *format)
{
    TEST_ASSERT_NOT_NULL(acmf_adapter_track_card(card));
    return acmf_adapter_track_handle(acmf_handle_open("adc", ACMF_CAP_INPUT,
                                                       format));
}

static acmf_handle_t *open_adc(acmf_card_t *card, bool stereo)
{
    return open_adc_format(card, stereo ? &(acmf_config_t){16000, 2, 16} :
                                         &s_adc_format);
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

static void wait_in_blocking_capture(adc_callback_blocker_t *blocker)
{
    struct timespec deadline;
    int result = deadline_after(&deadline, 5000) ? 0 : EINVAL;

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

static void blocking_capture(const acmf_capture_event_t *event, void *arg)
{
    (void)event;
    wait_in_blocking_capture(arg);
}

static void blocking_card_capture(const acmf_card_capture_event_t *event,
                                  void *arg)
{
    (void)event;
    wait_in_blocking_capture(arg);
}

static void *deliver_blocked_audio(void *arg)
{
    (void)arg;
    s_delivery_result = fake_lisa_audio_deliver(&s_delivery_sample, 1,
                                                NULL, 0);
    return NULL;
}

static void *close_blocked_adc(void *arg)
{
    s_close_result = acmf_adapter_close_handle(arg);
    return NULL;
}

static void *reopen_adc(void *arg)
{
    (void)arg;
    s_reopen_result = acmf_test_card_open_direct(s_reopen_card);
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
    s_close_result = -EINPROGRESS;
    s_reopen_card = NULL;
    s_reopen_result = -EINPROGRESS;
}

int card_adc_test_cleanup_concurrency(void)
{
    int errors = 0;

    fake_runtime_release_mutex_delete();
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
    if (s_close_thread_started) {
        if (pthread_join(s_close_thread, NULL) != 0) {
            errors++;
        } else {
            s_close_thread_started = false;
        }
    }
    if (s_reopen_thread_started) {
        if (pthread_join(s_reopen_thread, NULL) != 0) {
            errors++;
        } else {
            s_reopen_thread_started = false;
        }
    }
    fake_runtime_set_inside_interrupt(false);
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

void test_card_adc_open_and_close_own_record_lifecycle_in_order(void)
{
    fake_lisa_audio_snapshot_t snapshot;
    acmf_handle_t *handle = open_adc(acmf_card_adc_init(), false);

    TEST_ASSERT_NOT_NULL(handle);
    fake_lisa_audio_get_snapshot(&snapshot);
    TEST_ASSERT_EQUAL_UINT(5, snapshot.op_count);
    TEST_ASSERT_EQUAL_INT(FAKE_LISA_AUDIO_OP_RECORD_CONFIG, snapshot.ops[0]);
    TEST_ASSERT_EQUAL_INT(FAKE_LISA_AUDIO_OP_RECORD_SET_CHANNEL_GAIN, snapshot.ops[1]);
    TEST_ASSERT_EQUAL_INT(FAKE_LISA_AUDIO_OP_CALLBACK_REGISTER, snapshot.ops[2]);
    TEST_ASSERT_EQUAL_INT(FAKE_LISA_AUDIO_OP_RECORD_START, snapshot.ops[3]);
    TEST_ASSERT_EQUAL_INT(FAKE_LISA_AUDIO_OP_PHASE_COMPENSATION, snapshot.ops[4]);
    TEST_ASSERT_EQUAL_INT(30, snapshot.record_config.gain.analog_gain);
    TEST_ASSERT_EQUAL_INT(1, snapshot.record_config.gain.digital_gain);
    TEST_ASSERT_EQUAL_INT(30, snapshot.record_channel_gain.left.analog_gain);
    TEST_ASSERT_EQUAL_INT(1, snapshot.record_channel_gain.left.digital_gain);
    TEST_ASSERT_EQUAL_INT(20, snapshot.record_channel_gain.right.analog_gain);
    TEST_ASSERT_EQUAL_INT(-2, snapshot.record_channel_gain.right.digital_gain);
    TEST_ASSERT_TRUE(snapshot.record_config.enable_hpf);
    TEST_ASSERT_TRUE(snapshot.record_config.differential_input);
    TEST_ASSERT_EQUAL_UINT16(0, snapshot.phase.record_skip_samples);
    TEST_ASSERT_EQUAL_UINT16(0, snapshot.phase.echo_skip_samples);

    TEST_ASSERT_EQUAL_INT(0, acmf_adapter_close_handle(handle));
    fake_lisa_audio_get_snapshot(&snapshot);
    TEST_ASSERT_EQUAL_UINT(7, snapshot.op_count);
    TEST_ASSERT_EQUAL_INT(FAKE_LISA_AUDIO_OP_RECORD_STOP, snapshot.ops[5]);
    TEST_ASSERT_EQUAL_INT(FAKE_LISA_AUDIO_OP_CALLBACK_UNREGISTER, snapshot.ops[6]);
}

void test_card_adc_record_configuration_failure_is_clean(void)
{
    fake_lisa_audio_snapshot_t snapshot;

    fake_lisa_audio_set_record_config_result(-EIO);
    TEST_ASSERT_NULL(open_adc(acmf_card_adc_init(), false));
    fake_lisa_audio_get_snapshot(&snapshot);
    TEST_ASSERT_EQUAL_UINT(1, snapshot.record_config_calls);
    TEST_ASSERT_EQUAL_UINT(0, snapshot.register_calls);
    TEST_ASSERT_EQUAL_UINT(0, snapshot.record_start_calls);
}

void test_card_adc_channel_gain_failure_is_clean(void)
{
    fake_lisa_audio_snapshot_t snapshot;

    fake_lisa_audio_set_record_channel_gain_result(-EIO);
    TEST_ASSERT_NULL(open_adc(acmf_card_adc_init(), false));
    fake_lisa_audio_get_snapshot(&snapshot);
    TEST_ASSERT_EQUAL_UINT(1, snapshot.record_config_calls);
    TEST_ASSERT_EQUAL_UINT(1, snapshot.record_channel_gain_calls);
    TEST_ASSERT_EQUAL_UINT(0, snapshot.register_calls);
    TEST_ASSERT_EQUAL_UINT(0, snapshot.record_start_calls);
}

void test_card_adc_record_start_failure_unregisters_callback(void)
{
    fake_lisa_audio_snapshot_t snapshot;

    fake_lisa_audio_set_record_start_result(-EIO);
    TEST_ASSERT_NULL(open_adc(acmf_card_adc_init(), false));
    fake_lisa_audio_get_snapshot(&snapshot);
    TEST_ASSERT_EQUAL_UINT(1, snapshot.record_start_calls);
    TEST_ASSERT_EQUAL_UINT(0, snapshot.record_stop_calls);
    TEST_ASSERT_EQUAL_UINT(1, snapshot.unregister_calls);
    TEST_ASSERT_FALSE(snapshot.callback_registered);
}

void test_card_adc_phase_failure_stops_and_unregisters(void)
{
    fake_lisa_audio_snapshot_t snapshot;

    fake_lisa_audio_set_phase_result(-EIO);
    TEST_ASSERT_NULL(open_adc(acmf_card_adc_init(), false));
    fake_lisa_audio_get_snapshot(&snapshot);
    TEST_ASSERT_EQUAL_UINT(1, snapshot.phase_calls);
    TEST_ASSERT_EQUAL_UINT(1, snapshot.record_stop_calls);
    TEST_ASSERT_EQUAL_UINT(1, snapshot.unregister_calls);
    TEST_ASSERT_FALSE(snapshot.record_started);
    TEST_ASSERT_FALSE(snapshot.callback_registered);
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

void test_card_adc_read_returns_mutex_lock_failure(void)
{
    const int16_t input = 23;
    int16_t output = 0;
    acmf_handle_t *handle = open_adc(acmf_card_adc_init(), false);

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_TRUE(fake_lisa_audio_deliver(&input, 1, NULL, 0));
    fake_runtime_fail_mutex_lock(2);
    TEST_ASSERT_EQUAL_INT(LISA_FAIL,
                          acmf_handle_read(handle, &output, 1, 0));
    TEST_ASSERT_EQUAL_INT16(0, output);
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

void test_card_adc_isr_drops_input_before_touching_capture_or_ring(void)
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
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_read(handle, output, 2, 0));

    fake_runtime_set_inside_interrupt(false);
    TEST_ASSERT_TRUE(fake_lisa_audio_deliver(task_mic, 2, NULL, 0));
    TEST_ASSERT_EQUAL_INT(1, s_capture.calls);
    TEST_ASSERT_EQUAL_INT16_ARRAY(task_mic, s_capture.mic, 2);
    TEST_ASSERT_EQUAL_INT(2, acmf_handle_read(handle, output, 2, 0));
    TEST_ASSERT_EQUAL_INT16_ARRAY(task_mic, output, 2);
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

void test_card_adc_task_callback_and_close_complete_without_deadlock(void)
{
    acmf_card_t *card = acmf_card_adc_init();
    acmf_handle_t *handle = open_adc(card, false);
    size_t allocations_before_close;
    size_t mutexes_before_close;

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_capture_register(
                                 handle, blocking_capture, &s_blocker));
    reset_blocking_capture();
    TEST_ASSERT_EQUAL_INT(0, pthread_create(&s_delivery_thread, NULL,
                                            deliver_blocked_audio, NULL));
    s_delivery_thread_started = true;
    TEST_ASSERT_TRUE(wait_for_blocking_capture(1000));
    allocations_before_close = g_fake_runtime.outstanding_allocations;
    mutexes_before_close = g_fake_runtime.live_mutexes;

    TEST_ASSERT_EQUAL_INT(0, pthread_create(&s_close_thread, NULL,
                                            close_blocked_adc, handle));
    s_close_thread_started = true;
    TEST_ASSERT_EQUAL_size_t(allocations_before_close,
                             g_fake_runtime.outstanding_allocations);
    TEST_ASSERT_EQUAL_size_t(mutexes_before_close,
                             g_fake_runtime.live_mutexes);

    TEST_ASSERT_EQUAL_INT(0, card_adc_test_cleanup_concurrency());
    TEST_ASSERT_TRUE(s_delivery_result);
    TEST_ASSERT_EQUAL_INT(0, s_blocker.wait_result);
    TEST_ASSERT_EQUAL_INT(0, s_close_result);
    TEST_ASSERT_EQUAL_size_t(allocations_before_close - 3,
                             g_fake_runtime.outstanding_allocations);
    TEST_ASSERT_EQUAL_size_t(mutexes_before_close - 1,
                             g_fake_runtime.live_mutexes);
}

void test_card_adc_reopen_waits_until_callback_release_publishes_idle(void)
{
    acmf_card_t *card = acmf_adapter_track_card(acmf_card_adc_init());
    fake_lisa_audio_snapshot_t snapshot;
    int reopen_result;
    unsigned int delete_calls;
    unsigned int duplicate_delete_calls;

    TEST_ASSERT_NOT_NULL(card);
    TEST_ASSERT_EQUAL_INT(0, acmf_test_card_open_direct(card));
    reset_blocking_capture();
    TEST_ASSERT_EQUAL_INT(0, acmf_test_card_set_capture_direct(
                                 card, blocking_card_capture,
                                 &s_blocker));
    TEST_ASSERT_EQUAL_INT(0, pthread_create(&s_delivery_thread, NULL,
                                            deliver_blocked_audio, NULL));
    s_delivery_thread_started = true;
    TEST_ASSERT_TRUE(wait_for_blocking_capture(1000));

    fake_runtime_block_next_mutex_delete();
    acmf_test_card_close_direct(card);
    fake_lisa_audio_get_snapshot(&snapshot);
    TEST_ASSERT_EQUAL_UINT(0, snapshot.record_stop_calls);
    TEST_ASSERT_EQUAL_UINT(0, snapshot.unregister_calls);
    pthread_mutex_lock(&s_blocker.mutex);
    s_blocker.release = true;
    pthread_cond_broadcast(&s_blocker.cond);
    pthread_mutex_unlock(&s_blocker.mutex);
    TEST_ASSERT_TRUE(fake_runtime_wait_mutex_delete_blocked(1000));

    s_reopen_card = card;
    TEST_ASSERT_EQUAL_INT(0, pthread_create(&s_reopen_thread, NULL,
                                            reopen_adc, NULL));
    s_reopen_thread_started = true;
    TEST_ASSERT_EQUAL_INT(0, pthread_join(s_reopen_thread, NULL));
    s_reopen_thread_started = false;
    reopen_result = s_reopen_result;

    delete_calls = fake_runtime_mutex_delete_calls();
    duplicate_delete_calls = fake_runtime_duplicate_mutex_delete_calls();
    fake_runtime_release_mutex_delete();
    TEST_ASSERT_EQUAL_INT(0, pthread_join(s_delivery_thread, NULL));
    s_delivery_thread_started = false;
    fake_lisa_audio_get_snapshot(&snapshot);

    TEST_ASSERT_EQUAL_INT(-EBUSY, reopen_result);
    TEST_ASSERT_EQUAL_UINT(1, delete_calls);
    TEST_ASSERT_EQUAL_UINT(0, duplicate_delete_calls);
    TEST_ASSERT_TRUE(s_delivery_result);
    TEST_ASSERT_EQUAL_UINT(1, snapshot.record_stop_calls);
    TEST_ASSERT_EQUAL_UINT(1, snapshot.unregister_calls);

    TEST_ASSERT_EQUAL_INT(0, acmf_test_card_open_direct(card));
    acmf_test_card_close_direct(card);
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
    TEST_ASSERT_EQUAL_UINT(1, snapshot.record_stop_calls);
    TEST_ASSERT_FALSE(snapshot.callback_registered);
    TEST_ASSERT_FALSE(fake_lisa_audio_deliver(NULL, 0, NULL, 0));
}

static void assert_adc_channel_variant(acmf_card_t *card, bool stereo,
                                       lisa_audio_channel_t channel_mask,
                                       uint8_t channel_count)
{
    fake_lisa_audio_snapshot_t snapshot;
    acmf_hw_config_t config = {0};
    acmf_handle_t *handle = open_adc(card, stereo);

    TEST_ASSERT_NOT_NULL(handle);
    fake_lisa_audio_get_snapshot(&snapshot);
    TEST_ASSERT_EQUAL_INT(channel_mask,
                          snapshot.record_config.format.channels);
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_get_hw_config(handle, &config));
    TEST_ASSERT_EQUAL_UINT8(channel_count, config.channels);
}

void test_card_adc_stereo_uses_stereo_mask_and_two_channel_count(void)
{
    assert_adc_channel_variant(acmf_card_adc_stereo_init(), true,
                               LISA_AUDIO_CH_STEREO, 2);
}

void test_card_adc_mic0_uses_left_mask_and_one_channel_count(void)
{
    assert_adc_channel_variant(acmf_card_adc_mic0_init(), false,
                               LISA_AUDIO_CH_LEFT, 1);
}

void test_card_adc_mic1_uses_right_mask_and_one_channel_count(void)
{
    assert_adc_channel_variant(acmf_card_adc_mic1_init(), false,
                               LISA_AUDIO_CH_RIGHT, 1);
}

void test_card_adc_stop_failure_blocks_reopen_until_cleanup_retries(void)
{
    fake_lisa_audio_snapshot_t snapshot;
    acmf_card_t *card = acmf_card_adc_init();
    acmf_handle_t *handle = open_adc(card, false);
    size_t allocations_while_open;
    size_t mutexes_while_open;

    TEST_ASSERT_NOT_NULL(handle);
    allocations_while_open = g_fake_runtime.outstanding_allocations;
    mutexes_while_open = g_fake_runtime.live_mutexes;
    fake_lisa_audio_set_record_stop_result(-EIO);
    TEST_ASSERT_EQUAL_INT(0, acmf_adapter_close_handle(handle));
    fake_lisa_audio_get_snapshot(&snapshot);
    TEST_ASSERT_TRUE(snapshot.record_started);
    TEST_ASSERT_EQUAL_size_t(allocations_while_open,
                             g_fake_runtime.outstanding_allocations);
    TEST_ASSERT_EQUAL_size_t(mutexes_while_open,
                             g_fake_runtime.live_mutexes);
    TEST_ASSERT_NULL(open_adc(card, false));
    fake_lisa_audio_get_snapshot(&snapshot);
    TEST_ASSERT_EQUAL_UINT(1, snapshot.record_config_calls);
    TEST_ASSERT_EQUAL_UINT(2, snapshot.record_stop_calls);

    fake_lisa_audio_set_record_stop_result(0);
    handle = open_adc(card, false);
    TEST_ASSERT_NOT_NULL(handle);
    fake_lisa_audio_get_snapshot(&snapshot);
    TEST_ASSERT_EQUAL_UINT(3, snapshot.record_stop_calls);
    TEST_ASSERT_EQUAL_UINT(2, snapshot.record_config_calls);
    TEST_ASSERT_EQUAL_INT(FAKE_LISA_AUDIO_OP_RECORD_STOP, snapshot.ops[7]);
    TEST_ASSERT_EQUAL_INT(FAKE_LISA_AUDIO_OP_RECORD_STOP, snapshot.ops[8]);
    TEST_ASSERT_EQUAL_INT(FAKE_LISA_AUDIO_OP_RECORD_CONFIG, snapshot.ops[9]);
    TEST_ASSERT_EQUAL_INT(FAKE_LISA_AUDIO_OP_RECORD_SET_CHANNEL_GAIN,
                          snapshot.ops[10]);
    TEST_ASSERT_EQUAL_INT(FAKE_LISA_AUDIO_OP_CALLBACK_REGISTER,
                          snapshot.ops[11]);
    TEST_ASSERT_EQUAL_INT(FAKE_LISA_AUDIO_OP_RECORD_START, snapshot.ops[12]);
}

void test_card_adc_unregister_failure_blocks_reopen_until_cleanup_retries(void)
{
    fake_lisa_audio_snapshot_t snapshot;
    acmf_card_t *card = acmf_card_adc_init();
    acmf_handle_t *handle = open_adc(card, false);
    size_t allocations_while_open;
    size_t mutexes_while_open;

    TEST_ASSERT_NOT_NULL(handle);
    allocations_while_open = g_fake_runtime.outstanding_allocations;
    mutexes_while_open = g_fake_runtime.live_mutexes;
    fake_lisa_audio_set_unregister_result(-EIO);
    TEST_ASSERT_EQUAL_INT(0, acmf_adapter_close_handle(handle));
    fake_lisa_audio_get_snapshot(&snapshot);
    TEST_ASSERT_TRUE(snapshot.callback_registered);
    TEST_ASSERT_EQUAL_size_t(allocations_while_open,
                             g_fake_runtime.outstanding_allocations);
    TEST_ASSERT_EQUAL_size_t(mutexes_while_open,
                             g_fake_runtime.live_mutexes);
    TEST_ASSERT_NULL(open_adc(card, false));
    fake_lisa_audio_get_snapshot(&snapshot);
    TEST_ASSERT_EQUAL_UINT(1, snapshot.record_config_calls);
    TEST_ASSERT_EQUAL_UINT(2, snapshot.unregister_calls);

    fake_lisa_audio_set_unregister_result(0);
    handle = open_adc(card, false);
    TEST_ASSERT_NOT_NULL(handle);
    fake_lisa_audio_get_snapshot(&snapshot);
    TEST_ASSERT_EQUAL_UINT(3, snapshot.unregister_calls);
    TEST_ASSERT_EQUAL_UINT(2, snapshot.record_config_calls);
    TEST_ASSERT_EQUAL_INT(FAKE_LISA_AUDIO_OP_CALLBACK_UNREGISTER,
                          snapshot.ops[8]);
    TEST_ASSERT_EQUAL_INT(FAKE_LISA_AUDIO_OP_RECORD_CONFIG, snapshot.ops[9]);
    TEST_ASSERT_EQUAL_INT(FAKE_LISA_AUDIO_OP_RECORD_SET_CHANNEL_GAIN,
                          snapshot.ops[10]);
    TEST_ASSERT_EQUAL_INT(FAKE_LISA_AUDIO_OP_CALLBACK_REGISTER,
                          snapshot.ops[11]);
    TEST_ASSERT_EQUAL_INT(FAKE_LISA_AUDIO_OP_RECORD_START, snapshot.ops[12]);
}

void test_card_adc_stereo_read_preserves_interleaved_hardware_samples(void)
{
    const int16_t input[] = {1, 101, 2, 102, 3, 103};
    int16_t output[6] = {0};
    acmf_handle_t *handle = open_adc(acmf_card_adc_stereo_init(), true);

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_TRUE(fake_lisa_audio_deliver(input, 6, NULL, 0));
    TEST_ASSERT_EQUAL_INT(6, acmf_handle_read(handle, output, 6, 0));
    TEST_ASSERT_EQUAL_INT16_ARRAY(input, output, 6);
}

void test_card_adc_stereo_read_downmixes_to_mono(void)
{
    const int16_t input[] = {2, 4, -4, 2};
    const int16_t expected[] = {3, -1};
    int16_t output[2] = {0};
    acmf_handle_t *handle = open_adc_format(acmf_card_adc_stereo_init(),
                                             &(acmf_config_t){16000, 1, 16});

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_TRUE(fake_lisa_audio_deliver(input, 4, NULL, 0));
    TEST_ASSERT_EQUAL_INT(2, acmf_handle_read(handle, output, 2, 0));
    TEST_ASSERT_EQUAL_INT16_ARRAY(expected, output, 2);
}

void test_card_adc_stereo_read_downmixes_before_rate_conversion(void)
{
    const int16_t input[] = {1, 3, 3, 5, 5, 7, 7, 9};
    const int16_t expected[] = {3, 7};
    int16_t output[2] = {0};
    acmf_handle_t *handle = open_adc_format(acmf_card_adc_stereo_init(),
                                             &(acmf_config_t){8000, 1, 16});

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_TRUE(fake_lisa_audio_deliver(input, 8, NULL, 0));
    TEST_ASSERT_EQUAL_INT(2, acmf_handle_read(handle, output, 2, 0));
    TEST_ASSERT_EQUAL_INT16_ARRAY(expected, output, 2);
}

void test_card_adc_stereo_read_resamples_channels_independently(void)
{
    const int16_t input[] = {2, 20, 4, 40, 6, 60, 8, 80};
    const int16_t expected[] = {3, 30, 7, 70};
    int16_t output[4] = {0};
    acmf_handle_t *handle = open_adc_format(acmf_card_adc_stereo_init(),
                                             &(acmf_config_t){8000, 2, 16});

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_TRUE(fake_lisa_audio_deliver(input, 8, NULL, 0));
    TEST_ASSERT_EQUAL_INT(4, acmf_handle_read(handle, output, 4, 0));
    TEST_ASSERT_EQUAL_INT16_ARRAY(expected, output, 4);
}

void run_card_adc_tests(void)
{
    RUN_TEST(test_fake_lisa_device_readiness_contract_is_independent_of_adc);
    RUN_TEST(test_card_adc_missing_device_fails_open);
    RUN_TEST(test_card_adc_ring_allocation_failure_is_clean);
    RUN_TEST(test_card_adc_mutex_allocation_failures_are_clean);
    RUN_TEST(test_card_adc_mutex_backend_allocation_failure_is_clean);
    RUN_TEST(test_card_adc_callback_registration_failure_is_clean);
    RUN_TEST(test_card_adc_open_and_close_own_record_lifecycle_in_order);
    RUN_TEST(test_card_adc_record_configuration_failure_is_clean);
    RUN_TEST(test_card_adc_channel_gain_failure_is_clean);
    RUN_TEST(test_card_adc_record_start_failure_unregisters_callback);
    RUN_TEST(test_card_adc_phase_failure_stops_and_unregisters);
    RUN_TEST(test_card_adc_reads_callback_data_and_forwards_capture);
    RUN_TEST(test_card_adc_empty_read_honors_empty_ring_semantics);
    RUN_TEST(test_card_adc_read_returns_mutex_lock_failure);
    RUN_TEST(test_card_adc_ring_wrap_preserves_sample_order);
    RUN_TEST(test_card_adc_full_ring_discards_new_samples);
    RUN_TEST(test_card_adc_capture_forwards_mic_and_echo);
    RUN_TEST(test_card_adc_isr_drops_input_before_touching_capture_or_ring);
    RUN_TEST(test_card_adc_drain_waits_for_inflight_capture_before_close);
    RUN_TEST(test_card_adc_task_callback_and_close_complete_without_deadlock);
    RUN_TEST(test_card_adc_reopen_waits_until_callback_release_publishes_idle);
    RUN_TEST(test_card_adc_reports_fixed_hw_format_and_rejects_bad_io);
    RUN_TEST(test_card_adc_close_unregisters_callback_and_releases_ring);
    RUN_TEST(test_card_adc_stereo_uses_stereo_mask_and_two_channel_count);
    RUN_TEST(test_card_adc_mic0_uses_left_mask_and_one_channel_count);
    RUN_TEST(test_card_adc_mic1_uses_right_mask_and_one_channel_count);
    RUN_TEST(test_card_adc_stop_failure_blocks_reopen_until_cleanup_retries);
    RUN_TEST(test_card_adc_unregister_failure_blocks_reopen_until_cleanup_retries);
    RUN_TEST(test_card_adc_stereo_read_preserves_interleaved_hardware_samples);
    RUN_TEST(test_card_adc_stereo_read_downmixes_to_mono);
    RUN_TEST(test_card_adc_stereo_read_downmixes_before_rate_conversion);
    RUN_TEST(test_card_adc_stereo_read_resamples_channels_independently);
}
