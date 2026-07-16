#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "FreeRTOS.h"
#include "acmf_test_support.h"
#include "fake_acomp_tuner.h"
#include "fake_freertos.h"
#include "fake_runtime.h"
#include "semphr.h"
#include "stream_buffer.h"
#include "task.h"
#include "tuner/acomp_tuner.h"
#include "unity.h"

static TaskHandle_t s_task;
static SemaphoreHandle_t s_semaphore;
static StreamBufferHandle_t s_stream;
static StaticStreamBuffer_t s_stream_storage;
static uint8_t s_stream_bytes[8];
static atomic_int s_task_state;
static pthread_t s_deleter_thread;
static bool s_deleter_active;

typedef struct {
    TaskHandle_t task;
    atomic_int *ready;
    atomic_bool *go;
    bool reaper;
    size_t reaped;
} task_reap_race_arg_t;

static pthread_t s_race_threads[2];
static bool s_race_thread_active[2];
static task_reap_race_arg_t s_race_args[2];
static atomic_int s_race_ready;
static atomic_bool s_race_go;

static bool atomic_state_is(void *ctx)
{
    const int expected = *(const int *)ctx;

    return atomic_load_explicit(&s_task_state, memory_order_acquire) == expected;
}

static bool task_delete_requested(void *ctx)
{
    return fake_freertos_task_delete_requested(ctx);
}

static bool task_is_finished(void *ctx)
{
    return fake_freertos_task_finished(ctx);
}

static bool race_workers_ready(void *ctx)
{
    (void)ctx;
    return atomic_load_explicit(&s_race_ready, memory_order_acquire) == 2;
}

static void cancellable_task(void *arg)
{
    (void)arg;
    atomic_store_explicit(&s_task_state, 1, memory_order_release);
    for (;;) {
        vTaskDelay(1);
    }
}

static void self_deleting_task(void *arg)
{
    (void)arg;
    atomic_store_explicit(&s_task_state, 2, memory_order_release);
    vTaskDelete(NULL);
}

static void cancellation_disabled_task(void *arg)
{
    int previous_state;

    (void)arg;
    pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &previous_state);
    atomic_store_explicit(&s_task_state, 1, memory_order_release);
    while (atomic_load_explicit(&s_task_state, memory_order_acquire) != 2) {
        sched_yield();
    }
    pthread_setcancelstate(previous_state, NULL);
    pthread_testcancel();
}

static void *task_deleter(void *arg)
{
    vTaskDelete(arg);
    return NULL;
}

static void *task_reap_race_worker(void *arg)
{
    task_reap_race_arg_t *race = arg;

    atomic_fetch_add_explicit(race->ready, 1, memory_order_release);
    while (!atomic_load_explicit(race->go, memory_order_acquire)) {
        sched_yield();
    }
    if (race->reaper) {
        race->reaped = fake_freertos_reap_finished_tasks();
    } else {
        vTaskDelete(race->task);
    }
    return NULL;
}

static size_t task_reap_race_iterations(void)
{
    const char *value = getenv("ACMF_TASK_RACE_ITERATIONS");
    char *end = NULL;
    unsigned long iterations;

    if (value == NULL || *value == '\0') {
        return 32U;
    }
    iterations = strtoul(value, &end, 10);
    if (end == value || *end != '\0' || iterations == 0U || iterations > 10000U) {
        return 32U;
    }
    return (size_t)iterations;
}

static void semaphore_waiter(void *arg)
{
    SemaphoreHandle_t semaphore = arg;

    atomic_store_explicit(&s_task_state, 1, memory_order_release);
    if (xSemaphoreTake(semaphore, portMAX_DELAY) == pdPASS) {
        atomic_store_explicit(&s_task_state, 2, memory_order_release);
    }
}

static void stream_receiver(void *arg)
{
    StreamBufferHandle_t stream = arg;
    uint8_t received[3];

    atomic_store_explicit(&s_task_state, 1, memory_order_release);
    if (xStreamBufferReceive(stream, received, sizeof(received),
                             portMAX_DELAY) == sizeof(received) &&
        received[0] == 4U && received[1] == 5U && received[2] == 6U) {
        atomic_store_explicit(&s_task_state, 2, memory_order_release);
    }
}

void test_fake_runtime_cleanup(void)
{
    atomic_store_explicit(&s_race_go, true, memory_order_release);
    for (size_t i = 0; i < 2U; ++i) {
        if (s_race_thread_active[i]) {
            (void)pthread_cancel(s_race_threads[i]);
            (void)pthread_join(s_race_threads[i], NULL);
            s_race_thread_active[i] = false;
        }
    }
    if (s_deleter_active) {
        (void)pthread_cancel(s_deleter_thread);
        (void)pthread_join(s_deleter_thread, NULL);
        s_deleter_active = false;
    }
    atomic_store_explicit(&s_task_state, 2, memory_order_release);
    fake_freertos_force_cleanup();
    fake_acomp_tuner_force_cleanup();
    s_task = NULL;
    s_semaphore = NULL;
    s_stream = NULL;
}

void test_fake_runtime_reap_finished_tasks(void)
{
    (void)fake_freertos_reap_finished_tasks();
    if (s_task != NULL && !fake_freertos_task_is_registered(s_task)) {
        s_task = NULL;
    }
}

void test_fake_task_create_external_delete_and_self_delete(void)
{
    const int started = 1;
    const int self_started = 2;

    atomic_store(&s_task_state, 0);
    TEST_ASSERT_EQUAL_INT(pdPASS, xTaskCreate(cancellable_task, "cancel", 256,
                                             NULL, 1, &s_task));
    TEST_ASSERT_TRUE(acmf_test_wait_until(atomic_state_is, (void *)&started, 100));
    vTaskDelete(s_task);
    s_task = NULL;
    TEST_ASSERT_EQUAL_UINT64(0, g_fake_runtime.live_threads);

    atomic_store(&s_task_state, 0);
    TEST_ASSERT_EQUAL_INT(pdPASS, xTaskCreate(self_deleting_task, "self", 256,
                                             NULL, 1, &s_task));
    TEST_ASSERT_TRUE(acmf_test_wait_until(atomic_state_is, (void *)&self_started, 100));
    TEST_ASSERT_TRUE(acmf_test_wait_until(fake_freertos_no_active_tasks, NULL, 100));
    TEST_ASSERT_TRUE(fake_freertos_task_finished(s_task));
    TEST_ASSERT_FALSE(fake_freertos_no_live_tasks(NULL));
    TEST_ASSERT_EQUAL_UINT64(1, g_fake_runtime.live_threads);
    TEST_ASSERT_FALSE(fake_runtime_is_clean());
    TEST_ASSERT_EQUAL_UINT(1, fake_freertos_reap_finished_tasks());
    s_task = NULL;
    TEST_ASSERT_EQUAL_UINT64(0, g_fake_runtime.live_threads);
    TEST_ASSERT_TRUE(fake_freertos_no_live_tasks(NULL));
    TEST_ASSERT_TRUE(fake_runtime_is_clean());
}

void test_fake_task_delete_wait_is_cancel_safe(void)
{
    const int started = 1;

    atomic_store(&s_task_state, 0);
    TEST_ASSERT_EQUAL_INT(pdPASS, xTaskCreate(cancellation_disabled_task,
                                             "cancel-wait", 256, NULL, 1,
                                             &s_task));
    TEST_ASSERT_TRUE(acmf_test_wait_until(atomic_state_is, (void *)&started, 100));
    TEST_ASSERT_EQUAL_INT(0, pthread_create(&s_deleter_thread, NULL,
                                            task_deleter, s_task));
    s_deleter_active = true;
    TEST_ASSERT_TRUE(acmf_test_wait_until(task_delete_requested, s_task, 100));
    TEST_ASSERT_EQUAL_INT(0, pthread_cancel(s_deleter_thread));
    TEST_ASSERT_EQUAL_INT(0, pthread_join(s_deleter_thread, NULL));
    s_deleter_active = false;

    atomic_store_explicit(&s_task_state, 2, memory_order_release);
    vTaskDelete(s_task);
    s_task = NULL;
    TEST_ASSERT_TRUE(fake_runtime_is_clean());
}

void test_fake_task_reap_and_delete_are_serialized(void)
{
    const size_t iterations = task_reap_race_iterations();

    for (size_t iteration = 0; iteration < iterations; ++iteration) {
        atomic_store(&s_task_state, 0);
        TEST_ASSERT_EQUAL_INT(pdPASS, xTaskCreate(self_deleting_task,
                                                 "reap-race", 256, NULL, 1,
                                                 &s_task));
        TEST_ASSERT_TRUE(acmf_test_wait_until(task_is_finished, s_task, 100));

        atomic_store(&s_race_ready, 0);
        atomic_store(&s_race_go, false);
        memset(s_race_args, 0, sizeof(s_race_args));
        for (size_t i = 0; i < 2U; ++i) {
            s_race_args[i].task = s_task;
            s_race_args[i].ready = &s_race_ready;
            s_race_args[i].go = &s_race_go;
            s_race_args[i].reaper = i == 1U;
            TEST_ASSERT_EQUAL_INT(0, pthread_create(&s_race_threads[i], NULL,
                                                    task_reap_race_worker,
                                                    &s_race_args[i]));
            s_race_thread_active[i] = true;
        }
        TEST_ASSERT_TRUE(acmf_test_wait_until(race_workers_ready, NULL, 100));
        atomic_store_explicit(&s_race_go, true, memory_order_release);
        for (size_t i = 0; i < 2U; ++i) {
            TEST_ASSERT_EQUAL_INT(0, pthread_join(s_race_threads[i], NULL));
            s_race_thread_active[i] = false;
        }

        TEST_ASSERT_LESS_OR_EQUAL_UINT(1, s_race_args[1].reaped);
        TEST_ASSERT_FALSE(fake_freertos_task_is_registered(s_task));
        TEST_ASSERT_TRUE(fake_freertos_no_live_tasks(NULL));
        TEST_ASSERT_TRUE(fake_runtime_is_clean());
        vTaskDelete(s_task);
        s_task = NULL;
    }
}

void test_fake_task_delay_advances_virtual_time(void)
{
    TEST_ASSERT_EQUAL_UINT32(0, xTaskGetTickCount());
    vTaskDelay(17);
    TEST_ASSERT_EQUAL_UINT32(17, xTaskGetTickCount());
    vTaskDelay(UINT32_MAX);
    TEST_ASSERT_EQUAL_UINT32(16, xTaskGetTickCount());
}

void test_fake_semaphore_waiter_wakes_and_timeouts(void)
{
    const int waiting = 1;
    const int acquired = 2;

    s_semaphore = xSemaphoreCreateBinary();
    TEST_ASSERT_NOT_NULL(s_semaphore);
    TEST_ASSERT_EQUAL_INT(pdFALSE, xSemaphoreTake(s_semaphore, 0));
    TEST_ASSERT_EQUAL_INT(pdFALSE, xSemaphoreTake(s_semaphore, 2));

    atomic_store(&s_task_state, 0);
    TEST_ASSERT_EQUAL_INT(pdPASS, xTaskCreate(semaphore_waiter, "sem", 256,
                                             s_semaphore, 1, &s_task));
    TEST_ASSERT_TRUE(acmf_test_wait_until(atomic_state_is, (void *)&waiting, 100));
    TEST_ASSERT_EQUAL_INT(pdTRUE, xSemaphoreGive(s_semaphore));
    TEST_ASSERT_TRUE(acmf_test_wait_until(atomic_state_is, (void *)&acquired, 100));
    vTaskDelete(s_task);
    s_task = NULL;
    vSemaphoreDelete(s_semaphore);
    s_semaphore = NULL;
}

void test_fake_counting_semaphore_and_mutex(void)
{
    s_semaphore = xSemaphoreCreateCounting(2, 1);
    TEST_ASSERT_NOT_NULL(s_semaphore);
    TEST_ASSERT_EQUAL_INT(pdTRUE, xSemaphoreTake(s_semaphore, 0));
    TEST_ASSERT_EQUAL_INT(pdFALSE, xSemaphoreTake(s_semaphore, 0));
    TEST_ASSERT_EQUAL_INT(pdTRUE, xSemaphoreGive(s_semaphore));
    TEST_ASSERT_EQUAL_INT(pdTRUE, xSemaphoreGive(s_semaphore));
    TEST_ASSERT_EQUAL_INT(pdFALSE, xSemaphoreGive(s_semaphore));
    vSemaphoreDelete(s_semaphore);

    s_semaphore = xSemaphoreCreateMutex();
    TEST_ASSERT_NOT_NULL(s_semaphore);
    TEST_ASSERT_EQUAL_INT(pdTRUE, xSemaphoreTake(s_semaphore, 0));
    TEST_ASSERT_EQUAL_INT(pdFALSE, xSemaphoreTake(s_semaphore, 0));
    TEST_ASSERT_EQUAL_INT(pdTRUE, xSemaphoreGive(s_semaphore));
    vSemaphoreDelete(s_semaphore);
    s_semaphore = NULL;
}

void test_fake_stream_buffer_wrap_partial_reset_and_bytes(void)
{
    const uint8_t first[] = { 0, 1, 2, 3, 4, 5 };
    const uint8_t second[] = { 6, 7, 8, 9, 10, 11 };
    const uint8_t expected[] = { 4, 5, 6, 7, 8, 9, 10, 11 };
    uint8_t output[8] = { 0 };

    memset(&s_stream_storage, 0xa5, sizeof(s_stream_storage));
    s_stream = xStreamBufferCreateStatic(sizeof(s_stream_bytes), 1,
                                         s_stream_bytes, &s_stream_storage);
    TEST_ASSERT_NOT_NULL(s_stream);
    TEST_ASSERT_EQUAL_UINT(6, xStreamBufferSend(s_stream, first, sizeof(first), 0));
    TEST_ASSERT_EQUAL_UINT(6, xStreamBufferBytesAvailable(s_stream));
    TEST_ASSERT_EQUAL_UINT(4, xStreamBufferReceive(s_stream, output, 4, 0));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(first, output, 4);
    TEST_ASSERT_EQUAL_UINT(6, xStreamBufferSend(s_stream, second, sizeof(second), 0));
    TEST_ASSERT_EQUAL_UINT(8, xStreamBufferReceive(s_stream, output, sizeof(output), 0));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expected, output, sizeof(expected));
    TEST_ASSERT_EQUAL_UINT(0, xStreamBufferReceive(s_stream, output, 1, 0));
    TEST_ASSERT_EQUAL_UINT(3, xStreamBufferSend(s_stream, first, 3, 0));
    TEST_ASSERT_EQUAL_INT(pdPASS, xStreamBufferReset(s_stream));
    TEST_ASSERT_EQUAL_UINT(0, xStreamBufferBytesAvailable(s_stream));
    vStreamBufferDelete(s_stream);
    s_stream = NULL;
}

void test_fake_stream_buffer_blocked_receiver_wakes(void)
{
    const int waiting = 1;
    const int received = 2;
    const uint8_t payload[] = { 4, 5, 6 };

    s_stream = xStreamBufferCreateStatic(sizeof(s_stream_bytes), 3,
                                         s_stream_bytes, &s_stream_storage);
    TEST_ASSERT_NOT_NULL(s_stream);
    atomic_store(&s_task_state, 0);
    TEST_ASSERT_EQUAL_INT(pdPASS, xTaskCreate(stream_receiver, "stream", 256,
                                             s_stream, 1, &s_task));
    TEST_ASSERT_TRUE(acmf_test_wait_until(atomic_state_is, (void *)&waiting, 100));
    TEST_ASSERT_EQUAL_UINT(sizeof(payload),
                           xStreamBufferSend(s_stream, payload,
                                             sizeof(payload), 0));
    TEST_ASSERT_TRUE(acmf_test_wait_until(atomic_state_is, (void *)&received, 100));
    vTaskDelete(s_task);
    s_task = NULL;
    vStreamBufferDelete(s_stream);
    s_stream = NULL;
}

static unsigned s_callback_count;
static uint32_t s_callback_event;

static void tuner_callback(uint32_t event, void *event_data,
                           uint32_t event_data_len, void *priv)
{
    (void)event_data;
    (void)event_data_len;
    TEST_ASSERT_EQUAL_PTR((void *)0x1234, priv);
    s_callback_count++;
    s_callback_event = event;
}

void test_fake_acomp_callback_and_ordered_control_calls(void)
{
    fake_acomp_tuner_state_t state;

    s_callback_count = 0;
    s_callback_event = 0;
    TEST_ASSERT_EQUAL_INT(0, acomp_tuner_init());
    TEST_ASSERT_EQUAL_INT(0, acomp_tuner_add_callback(TUNER_CB_EVENT_STREAM_UPDATE,
                                                      tuner_callback, (void *)0x1234));
    TEST_ASSERT_TRUE(fake_acomp_tuner_inject_event(TUNER_CB_EVENT_STREAM_UPDATE,
                                                   NULL, 0));
    TEST_ASSERT_EQUAL_UINT(1, s_callback_count);
    TEST_ASSERT_EQUAL_UINT32(TUNER_CB_EVENT_STREAM_UPDATE, s_callback_event);
    TEST_ASSERT_EQUAL_INT(0, acomp_tuner_start());
    TEST_ASSERT_EQUAL_INT(0, acomp_tuner_enable(1));
    TEST_ASSERT_EQUAL_INT(0, acomp_tuner_stop());
    TEST_ASSERT_EQUAL_INT(0, acomp_tuner_remove_callback(tuner_callback));
    TEST_ASSERT_FALSE(fake_acomp_tuner_inject_event(TUNER_CB_EVENT_STREAM_UPDATE,
                                                    NULL, 0));
    TEST_ASSERT_EQUAL_UINT(1, s_callback_count);
    TEST_ASSERT_EQUAL_UINT32(TUNER_CB_EVENT_STREAM_UPDATE, s_callback_event);
    TEST_ASSERT_EQUAL_INT(0, acomp_tuner_cleanup());
    fake_acomp_tuner_get_state(&state);
    TEST_ASSERT_EQUAL_UINT(7, state.ordered_call_count);
    TEST_ASSERT_EQUAL_INT(FAKE_ACOMP_OP_INIT, state.ordered_calls[0]);
    TEST_ASSERT_EQUAL_INT(FAKE_ACOMP_OP_ADD_CALLBACK, state.ordered_calls[1]);
    TEST_ASSERT_EQUAL_INT(FAKE_ACOMP_OP_START, state.ordered_calls[2]);
    TEST_ASSERT_EQUAL_INT(FAKE_ACOMP_OP_ENABLE, state.ordered_calls[3]);
    TEST_ASSERT_EQUAL_INT(FAKE_ACOMP_OP_STOP, state.ordered_calls[4]);
    TEST_ASSERT_EQUAL_INT(FAKE_ACOMP_OP_REMOVE_CALLBACK, state.ordered_calls[5]);
    TEST_ASSERT_EQUAL_INT(FAKE_ACOMP_OP_CLEANUP, state.ordered_calls[6]);
    TEST_ASSERT_EQUAL_PTR(tuner_callback, state.last_removed_callback);
    TEST_ASSERT_EQUAL_UINT(1, state.call_count[FAKE_ACOMP_OP_REMOVE_CALLBACK]);
}

void test_fake_acomp_results_are_independent_and_arguments_are_snapshotted(void)
{
    fake_acomp_tuner_state_t state;
    uint8_t parameter[] = { 2, 4, 6, 8 };
    acomp_stream_chn_create_desc_t desc = {
        .cname = "host.output",
        .direction = ACOMP_STREAM_DIRECTION_R2M,
        .index = 3,
        .buffer_size = 2048,
        .num_descs = 4,
        .kick_policy = 1,
    };

    fake_acomp_tuner_set_result(FAKE_ACOMP_OP_INIT, -17);
    fake_acomp_tuner_set_result(FAKE_ACOMP_OP_SET_VOLUME, -23);
    TEST_ASSERT_EQUAL_INT(-17, acomp_tuner_init());
    TEST_ASSERT_EQUAL_INT(0, acomp_tuner_start());
    TEST_ASSERT_EQUAL_INT(0, acomp_tuner_set_samplerate(48000.0f));
    TEST_ASSERT_EQUAL_INT(-23, acomp_tuner_set_volume(0.5f));
    TEST_ASSERT_EQUAL_INT(0, acomp_tuner_set_param(parameter,
                                                   sizeof(parameter)));
    TEST_ASSERT_EQUAL_INT(0, acomp_tuner_stream_ch_enable(3, &desc));
    memset(parameter, 0, sizeof(parameter));

    fake_acomp_tuner_get_state(&state);
    TEST_ASSERT_EQUAL_FLOAT(48000.0f, state.last_samplerate);
    TEST_ASSERT_EQUAL_FLOAT(0.5f, state.last_volume);
    TEST_ASSERT_EQUAL_UINT32(4, state.last_param_length);
    TEST_ASSERT_EQUAL_UINT8(2, state.last_param[0]);
    TEST_ASSERT_EQUAL_INT(3, state.last_stream_channel);
    TEST_ASSERT_EQUAL_STRING("host.output", state.last_stream_name);
    TEST_ASSERT_EQUAL_INT(ACOMP_STREAM_DIRECTION_R2M,
                          state.last_stream_desc.direction);
    TEST_ASSERT_EQUAL_UINT32(2048, state.last_stream_desc.buffer_size);
}

void test_fake_acomp_tx_allocation_and_submission(void)
{
    fake_acomp_tuner_state_t state;
    uint32_t length = 0;
    uint16_t descriptor = 0;
    uint8_t *buffer = acomp_tuner_stream_tx_buffer_alloc(0, &length, &descriptor);
    const uint8_t payload[] = { 9, 8, 7, 6 };
    uint8_t *reused_buffer;
    uint32_t reused_length = 0;
    uint16_t reused_descriptor = UINT16_MAX;

    TEST_ASSERT_NOT_NULL(buffer);
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(sizeof(payload), length);
    TEST_ASSERT_EQUAL_UINT64(1, g_fake_runtime.unsubmitted_tx_buffers);
    TEST_ASSERT_FALSE(fake_runtime_is_clean());
    memcpy(buffer, payload, sizeof(payload));
    fake_acomp_tuner_set_result(FAKE_ACOMP_OP_TX_SUBMIT, -31);
    TEST_ASSERT_EQUAL_INT(-31, acomp_tuner_stream_tx_buffer_submit(
                                   0, buffer, sizeof(payload), descriptor));
    fake_acomp_tuner_get_state(&state);
    TEST_ASSERT_EQUAL_UINT(1, state.outstanding_tx_buffers);
    TEST_ASSERT_EQUAL_UINT64(1, g_fake_runtime.unsubmitted_tx_buffers);
    TEST_ASSERT_FALSE(fake_runtime_is_clean());
    fake_acomp_tuner_set_result(FAKE_ACOMP_OP_TX_SUBMIT, 0);
    TEST_ASSERT_EQUAL_INT(0, acomp_tuner_stream_tx_buffer_submit(
                                 0, buffer, sizeof(payload), descriptor));
    TEST_ASSERT_EQUAL_INT(-1, acomp_tuner_stream_tx_buffer_submit(
                                  0, buffer, sizeof(payload), descriptor));
    fake_acomp_tuner_get_state(&state);
    TEST_ASSERT_EQUAL_INT(0, state.last_tx_channel);
    TEST_ASSERT_EQUAL_UINT16(descriptor, state.last_tx_descriptor);
    TEST_ASSERT_EQUAL_UINT32(sizeof(payload), state.last_tx_length);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(payload, state.last_tx_data, sizeof(payload));
    TEST_ASSERT_EQUAL_UINT(0, state.outstanding_tx_buffers);
    TEST_ASSERT_EQUAL_UINT(1, state.duplicate_tx_submissions);
    TEST_ASSERT_EQUAL_UINT64(0, g_fake_runtime.unsubmitted_tx_buffers);
    TEST_ASSERT_EQUAL_UINT(3, state.call_count[FAKE_ACOMP_OP_TX_SUBMIT]);

    reused_buffer = acomp_tuner_stream_tx_buffer_alloc(0, &reused_length,
                                                       &reused_descriptor);
    TEST_ASSERT_EQUAL_PTR(buffer, reused_buffer);
    TEST_ASSERT_EQUAL_UINT16(descriptor, reused_descriptor);
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(sizeof(payload), reused_length);
    memcpy(reused_buffer, payload, sizeof(payload));
    TEST_ASSERT_EQUAL_INT(0, acomp_tuner_stream_tx_buffer_submit(
                                 0, reused_buffer, sizeof(payload),
                                 reused_descriptor));
    fake_acomp_tuner_get_state(&state);
    TEST_ASSERT_EQUAL_UINT(0, state.outstanding_tx_buffers);
    TEST_ASSERT_EQUAL_UINT(1, state.duplicate_tx_submissions);
    TEST_ASSERT_EQUAL_UINT(4, state.call_count[FAKE_ACOMP_OP_TX_SUBMIT]);
    TEST_ASSERT_TRUE(fake_runtime_is_clean());
}

void test_fake_acomp_rx_release_is_exactly_once(void)
{
    fake_acomp_tuner_state_t state;
    const uint8_t payload[] = { 1, 3, 5, 7, 9 };
    uint32_t length = 0;
    uint16_t descriptor = 0;
    void *buffer;

    TEST_ASSERT_TRUE(fake_acomp_tuner_inject_rx(1, payload, sizeof(payload), 7));
    buffer = acomp_tuner_stream_rx_buffer_get(1, &length, &descriptor);
    TEST_ASSERT_NOT_NULL(buffer);
    TEST_ASSERT_EQUAL_UINT32(sizeof(payload), length);
    TEST_ASSERT_EQUAL_UINT16(7, descriptor);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(payload, buffer, sizeof(payload));
    TEST_ASSERT_EQUAL_UINT64(1, g_fake_runtime.unreleased_rx_buffers);
    TEST_ASSERT_FALSE(fake_runtime_is_clean());
    fake_acomp_tuner_set_result(FAKE_ACOMP_OP_RX_RELEASE, -37);
    TEST_ASSERT_EQUAL_INT(-37, acomp_tuner_stream_rx_buffer_release(
                                   1, descriptor, length, buffer));
    fake_acomp_tuner_get_state(&state);
    TEST_ASSERT_EQUAL_UINT(1, state.checked_out_rx_buffers);
    TEST_ASSERT_EQUAL_UINT64(1, g_fake_runtime.unreleased_rx_buffers);
    TEST_ASSERT_FALSE(fake_runtime_is_clean());
    fake_acomp_tuner_set_result(FAKE_ACOMP_OP_RX_RELEASE, 0);
    TEST_ASSERT_EQUAL_INT(0, acomp_tuner_stream_rx_buffer_release(
                                 1, descriptor, length, buffer));
    TEST_ASSERT_EQUAL_INT(-1, acomp_tuner_stream_rx_buffer_release(
                                  1, descriptor, length, buffer));
    fake_acomp_tuner_get_state(&state);
    TEST_ASSERT_EQUAL_UINT(1, state.duplicate_rx_releases);
    TEST_ASSERT_EQUAL_UINT64(0, g_fake_runtime.unreleased_rx_buffers);
    TEST_ASSERT_TRUE(fake_runtime_is_clean());
}
