#include "acmf.h"
#include "acmf_bt.h"
#include "bt_audio_interface_virtual.h"
#include "fake_runtime.h"
#include "unity.h"

#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

extern void acmf_card_bt_init(void);
extern acmf_card_t *acmf_card_bt_register(acmf_cap_t caps);
extern int acmf_card_bt_prepare_a2dp_async(uint32_t generation,
                                           acmf_bt_prepare_cb_t callback,
                                           void *user_data);
extern void acmf_test_card_dispatch_capture_direct(acmf_card_t *card,
                                                   const int16_t *data,
                                                   int samples);

acmf_card_t *acmf_adapter_track_card(acmf_card_t *card);
acmf_handle_t *acmf_adapter_track_handle(acmf_handle_t *handle);
int acmf_adapter_close_handle(acmf_handle_t *handle);

static const acmf_config_t s_a2dp_format = {48000, 2, 16};
static const acmf_config_t s_hfp_format = {8000, 1, 16};

typedef struct {
    pthread_t thread;
    bool active;
    acmf_cap_t caps;
    acmf_config_t format;
    acmf_handle_t *result;
} bt_open_fixture_t;

typedef struct {
    unsigned int calls;
    int mic_samples;
    int echo_samples;
    int16_t mic[32];
} bt_capture_fixture_t;

typedef struct {
    pthread_t thread;
    bool active;
    const int16_t *samples;
    size_t sample_count;
} bt_inject_fixture_t;

typedef struct {
    pthread_t thread;
    bool active;
    acmf_handle_t *handle;
    const int16_t *samples;
    int sample_count;
    int result;
} bt_write_fixture_t;

static bt_open_fixture_t s_open_fixture;
static bt_capture_fixture_t s_capture_fixture;
static bt_inject_fixture_t s_inject_fixture;
static bt_write_fixture_t s_write_fixture;
static unsigned int s_prepare_complete_calls;
static uint32_t s_prepare_complete_generation;

static void card_prepare_complete(uint32_t generation, int status,
                                  void *user_data)
{
    (void)status;
    (void)user_data;
    s_prepare_complete_calls++;
    s_prepare_complete_generation = generation;
}

static acmf_card_t *register_bt_card(acmf_cap_t caps)
{
    acmf_card_bt_init();
    return acmf_adapter_track_card(acmf_card_bt_register(caps));
}

static acmf_handle_t *open_bt(acmf_cap_t caps, const acmf_config_t *format)
{
    TEST_ASSERT_NOT_NULL(register_bt_card(caps));
    return acmf_adapter_track_handle(
        acmf_handle_open("bluetooth", caps, format));
}

static void *open_bt_thread(void *arg)
{
    bt_open_fixture_t *fixture = arg;

    fixture->result = acmf_handle_open("bluetooth", fixture->caps,
                                       &fixture->format);
    return NULL;
}

static bool begin_async_open(acmf_cap_t caps, const acmf_config_t *format)
{
    memset(&s_open_fixture, 0, sizeof(s_open_fixture));
    s_open_fixture.caps = caps;
    s_open_fixture.format = *format;
    if (pthread_create(&s_open_fixture.thread, NULL, open_bt_thread,
                       &s_open_fixture) != 0) {
        return false;
    }
    s_open_fixture.active = true;
    return true;
}

static acmf_handle_t *finish_async_open(void)
{
    acmf_handle_t *result;

    if (!s_open_fixture.active ||
        pthread_join(s_open_fixture.thread, NULL) != 0) {
        return NULL;
    }
    s_open_fixture.active = false;
    result = s_open_fixture.result;
    s_open_fixture.result = NULL;
    return acmf_adapter_track_handle(result);
}

static void *inject_hfp_thread(void *arg)
{
    bt_inject_fixture_t *fixture = arg;

    fake_bt_inject_hfp(fixture->samples, fixture->sample_count);
    return NULL;
}

static bool inject_hfp_from_thread(const int16_t *samples, size_t sample_count)
{
    memset(&s_inject_fixture, 0, sizeof(s_inject_fixture));
    s_inject_fixture.samples = samples;
    s_inject_fixture.sample_count = sample_count;
    if (pthread_create(&s_inject_fixture.thread, NULL, inject_hfp_thread,
                       &s_inject_fixture) != 0) {
        return false;
    }
    s_inject_fixture.active = true;
    if (pthread_join(s_inject_fixture.thread, NULL) != 0) {
        return false;
    }
    s_inject_fixture.active = false;
    return true;
}

static void *write_frame_thread(void *arg)
{
    bt_write_fixture_t *fixture = arg;

    fixture->result = acmf_handle_write_frame(fixture->handle,
                                               fixture->samples,
                                               fixture->sample_count);
    return NULL;
}

static bool begin_write_frame(acmf_handle_t *handle, const int16_t *samples,
                              int sample_count)
{
    memset(&s_write_fixture, 0, sizeof(s_write_fixture));
    s_write_fixture.handle = handle;
    s_write_fixture.samples = samples;
    s_write_fixture.sample_count = sample_count;
    s_write_fixture.result = -EIO;
    if (pthread_create(&s_write_fixture.thread, NULL, write_frame_thread,
                       &s_write_fixture) != 0) {
        return false;
    }
    s_write_fixture.active = true;
    return true;
}

static int finish_write_frame(void)
{
    int result;

    if (!s_write_fixture.active ||
        pthread_join(s_write_fixture.thread, NULL) != 0) {
        return -EIO;
    }
    s_write_fixture.active = false;
    result = s_write_fixture.result;
    return result;
}

int card_bt_test_cleanup_concurrency(void)
{
    fake_bt_set_block_write(false);
    if (s_write_fixture.active) {
        if (pthread_join(s_write_fixture.thread, NULL) != 0) {
            return -1;
        }
        s_write_fixture.active = false;
    }
    if (s_inject_fixture.active) {
        if (pthread_join(s_inject_fixture.thread, NULL) != 0) {
            return -1;
        }
        s_inject_fixture.active = false;
    }
    if (!s_open_fixture.active) {
        return 0;
    }
    fake_bt_complete_open(48000, 2);
    if (pthread_join(s_open_fixture.thread, NULL) != 0) {
        return -1;
    }
    s_open_fixture.active = false;
    if (s_open_fixture.result != NULL) {
        (void)acmf_handle_close(s_open_fixture.result);
        s_open_fixture.result = NULL;
    }
    return 0;
}

void test_card_bt_profile_switch_rejects_active_write_transactionally(void)
{
    static const int16_t samples[] = {1, -2, 3, -4};
    acmf_card_t *card;
    acmf_handle_t *handle;
    acmf_hw_config_t hw = {0};
    fake_bt_snapshot_t snapshot;

    TEST_ASSERT_EQUAL_INT(0, acmf_bt_set_profile(ACMF_BT_PROFILE_A2DP));
    TEST_ASSERT_EQUAL_INT(0, acmf_bt_register());
    card = acmf_card_find("bluetooth");
    TEST_ASSERT_NOT_NULL(card);
    handle = acmf_adapter_track_handle(acmf_handle_open(
        "bluetooth", ACMF_CAP_OUTPUT, &s_a2dp_format));
    TEST_ASSERT_NOT_NULL(handle);

    fake_bt_set_block_write(true);
    TEST_ASSERT_TRUE(begin_write_frame(handle, samples,
                                       (int)(sizeof(samples) / sizeof(samples[0]))));
    TEST_ASSERT_TRUE(fake_bt_wait_for_write_blocked(500U));

    TEST_ASSERT_EQUAL_INT(-EBUSY, acmf_bt_set_profile(ACMF_BT_PROFILE_HFP));
    TEST_ASSERT_EQUAL_INT(ACMF_BT_PROFILE_A2DP, acmf_bt_get_profile());
    TEST_ASSERT_EQUAL_INT(ACMF_CAP_OUTPUT, acmf_card_get_caps(card));
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_get_hw_config(handle, &hw));
    TEST_ASSERT_EQUAL_UINT32(48000, hw.sample_rate);
    TEST_ASSERT_EQUAL_UINT8(2, hw.channels);
    TEST_ASSERT_TRUE(fake_bt_get_snapshot(&snapshot));
    TEST_ASSERT_EQUAL_INT(VINTF_PROFILE_PLAYBACK, snapshot.profile);

    fake_bt_set_block_write(false);
    TEST_ASSERT_EQUAL_INT(0, finish_write_frame());

    TEST_ASSERT_EQUAL_INT(0, acmf_bt_set_profile(ACMF_BT_PROFILE_HFP));
    TEST_ASSERT_EQUAL_INT(ACMF_BT_PROFILE_HFP, acmf_bt_get_profile());
    TEST_ASSERT_EQUAL_INT(ACMF_CAP_INPUT | ACMF_CAP_OUTPUT,
                          acmf_card_get_caps(card));
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_get_hw_config(handle, &hw));
    TEST_ASSERT_EQUAL_UINT32(8000, hw.sample_rate);
    TEST_ASSERT_EQUAL_UINT8(1, hw.channels);
}

void test_card_bt_profile_switch_does_not_commit_when_rebuild_fails(void)
{
    static const int16_t samples[] = {11, -12, 13, -14};
    acmf_card_t *card;
    acmf_handle_t *handle;
    acmf_hw_config_t hw = {0};
    fake_bt_snapshot_t snapshot;

    TEST_ASSERT_EQUAL_INT(0, acmf_bt_set_profile(ACMF_BT_PROFILE_A2DP));
    TEST_ASSERT_EQUAL_INT(0, acmf_bt_register());
    card = acmf_card_find("bluetooth");
    TEST_ASSERT_NOT_NULL(card);
    handle = acmf_adapter_track_handle(acmf_handle_open(
        "bluetooth", ACMF_CAP_OUTPUT, &s_a2dp_format));
    TEST_ASSERT_NOT_NULL(handle);

    fake_bt_set_next_open_result(BT_AUDIO_ERR_INTERFACE_FAILED);
    TEST_ASSERT_NOT_EQUAL(0, acmf_bt_set_profile(ACMF_BT_PROFILE_HFP));
    TEST_ASSERT_EQUAL_INT(ACMF_BT_PROFILE_A2DP, acmf_bt_get_profile());
    TEST_ASSERT_EQUAL_INT(ACMF_CAP_OUTPUT, acmf_card_get_caps(card));
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_get_hw_config(handle, &hw));
    TEST_ASSERT_EQUAL_UINT32(48000, hw.sample_rate);
    TEST_ASSERT_EQUAL_UINT8(2, hw.channels);
    TEST_ASSERT_TRUE(fake_bt_get_snapshot(&snapshot));
    TEST_ASSERT_EQUAL_INT(VINTF_PROFILE_PLAYBACK, snapshot.profile);
    TEST_ASSERT_TRUE(snapshot.profile_open);
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_write_frame(handle, samples, 4));
    TEST_ASSERT_TRUE(fake_bt_get_snapshot(&snapshot));
    TEST_ASSERT_EQUAL_UINT(1, snapshot.write_calls);
    TEST_ASSERT_EQUAL_UINT(sizeof(samples), snapshot.write_size);
    TEST_ASSERT_EQUAL_MEMORY(samples, snapshot.write_data, sizeof(samples));
}

void test_card_bt_profile_switch_rollback_failure_blocks_pcm_io(void)
{
    static const int16_t samples[] = {21, -22, 23, -24};
    acmf_card_t *card;
    acmf_handle_t *handle;
    fake_bt_snapshot_t snapshot;

    TEST_ASSERT_EQUAL_INT(0, acmf_bt_set_profile(ACMF_BT_PROFILE_A2DP));
    TEST_ASSERT_EQUAL_INT(0, acmf_bt_register());
    card = acmf_card_find("bluetooth");
    TEST_ASSERT_NOT_NULL(card);
    handle = acmf_adapter_track_handle(acmf_handle_open(
        "bluetooth", ACMF_CAP_OUTPUT, &s_a2dp_format));
    TEST_ASSERT_NOT_NULL(handle);

    /* Both the target HFP open and the old A2DP rollback open fail. */
    fake_bt_set_open_result(BT_AUDIO_ERR_INTERFACE_FAILED);
    TEST_ASSERT_NOT_EQUAL(0, acmf_bt_set_profile(ACMF_BT_PROFILE_HFP));
    TEST_ASSERT_EQUAL_INT(ACMF_BT_PROFILE_A2DP, acmf_bt_get_profile());
    TEST_ASSERT_EQUAL_INT(ACMF_CAP_OUTPUT, acmf_card_get_caps(card));
    TEST_ASSERT_NOT_EQUAL(0, acmf_handle_write_frame(handle, samples, 4));
    TEST_ASSERT_TRUE(fake_bt_get_snapshot(&snapshot));
    TEST_ASSERT_EQUAL_UINT(0, snapshot.write_calls);
    TEST_ASSERT_FALSE(snapshot.profile_open);
}

static void capture_callback(const acmf_capture_event_t *event, void *user_data)
{
    bt_capture_fixture_t *fixture = user_data;
    int copy_samples = event->mic_samples;

    if (copy_samples > (int)(sizeof(fixture->mic) / sizeof(fixture->mic[0]))) {
        copy_samples = (int)(sizeof(fixture->mic) / sizeof(fixture->mic[0]));
    }
    fixture->calls++;
    fixture->mic_samples = event->mic_samples;
    fixture->echo_samples = event->echo_samples;
    if (copy_samples > 0) {
        memcpy(fixture->mic, event->mic_data,
               (size_t)copy_samples * sizeof(fixture->mic[0]));
    }
}

void test_card_bt_rollback_error_blocks_capture_until_recovered(void)
{
    static const int16_t mic_samples[] = {31, -32, 33, -34};
    acmf_card_t *card;
    acmf_handle_t *handle;

    memset(&s_capture_fixture, 0, sizeof(s_capture_fixture));
    TEST_ASSERT_EQUAL_INT(0, acmf_bt_set_profile(ACMF_BT_PROFILE_HFP));
    TEST_ASSERT_EQUAL_INT(0, acmf_bt_register());
    card = acmf_card_find("bluetooth");
    TEST_ASSERT_NOT_NULL(card);
    handle = acmf_adapter_track_handle(acmf_handle_open(
        "bluetooth", ACMF_CAP_INPUT, &s_hfp_format));
    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_capture_register(
                                 handle, capture_callback, &s_capture_fixture));

    fake_bt_set_open_result(BT_AUDIO_ERR_INTERFACE_FAILED);
    TEST_ASSERT_NOT_EQUAL(0, acmf_bt_set_profile(ACMF_BT_PROFILE_A2DP));
    TEST_ASSERT_NOT_EQUAL(0, acmf_handle_capture_register(
                                 handle, capture_callback, &s_capture_fixture));
    acmf_test_card_dispatch_capture_direct(card, mic_samples, 4);
    TEST_ASSERT_EQUAL_UINT(0, s_capture_fixture.calls);

    fake_bt_set_open_result(BT_AUDIO_OK);
    TEST_ASSERT_EQUAL_INT(0, acmf_bt_set_profile(ACMF_BT_PROFILE_HFP));
    fake_bt_inject_hfp(mic_samples, 4);
    TEST_ASSERT_EQUAL_UINT(1, s_capture_fixture.calls);
    TEST_ASSERT_EQUAL_INT(4, s_capture_fixture.mic_samples);
    TEST_ASSERT_EQUAL_INT16_ARRAY(mic_samples, s_capture_fixture.mic, 4);
}

void test_card_bt_a2dp_open_negotiates_encode_write_drain_and_close(void)
{
    const int16_t samples[] = {1, -2, 3, -4};
    fake_bt_snapshot_t snapshot;
    acmf_hw_config_t hw = {0};
    acmf_handle_t *handle;

    TEST_ASSERT_EQUAL_INT(0, acmf_bt_set_profile(ACMF_BT_PROFILE_A2DP));
    fake_bt_set_auto_format(48000, 2);
    handle = open_bt(ACMF_CAP_OUTPUT, &s_a2dp_format);
    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_get_hw_config(handle, &hw));
    TEST_ASSERT_EQUAL_UINT32(48000, hw.sample_rate);
    TEST_ASSERT_EQUAL_UINT8(2, hw.channels);
    TEST_ASSERT_EQUAL_UINT8(16, hw.bits_per_sample);
    TEST_ASSERT_EQUAL_INT(4, acmf_handle_write(handle, samples, 4));
    TEST_ASSERT_EQUAL_INT(0, acmf_adapter_close_handle(handle));

    TEST_ASSERT_TRUE(fake_bt_get_snapshot(&snapshot));
    TEST_ASSERT_EQUAL_INT(VINTF_PROFILE_PLAYBACK, snapshot.profile);
    TEST_ASSERT_EQUAL_UINT(1, snapshot.open_calls);
    TEST_ASSERT_EQUAL_UINT(1, snapshot.encode_mode_calls);
    TEST_ASSERT_TRUE(snapshot.encode_pcm);
    TEST_ASSERT_EQUAL_UINT(1, snapshot.write_calls);
    TEST_ASSERT_EQUAL_UINT(sizeof(samples), snapshot.write_size);
    TEST_ASSERT_EQUAL_MEMORY(samples, snapshot.write_data, sizeof(samples));
    TEST_ASSERT_EQUAL_UINT(1, snapshot.drain_calls);
    TEST_ASSERT_EQUAL_UINT32(500, snapshot.drain_timeout_ms);
    TEST_ASSERT_EQUAL_UINT(1, snapshot.close_calls);
    TEST_ASSERT_EQUAL_UINT(4, g_fake_runtime.call_count);
    TEST_ASSERT_EQUAL_INT(FAKE_CALL_BT_OPEN, g_fake_runtime.calls[0]);
    TEST_ASSERT_EQUAL_INT(FAKE_CALL_BT_WRITE, g_fake_runtime.calls[1]);
    TEST_ASSERT_EQUAL_INT(FAKE_CALL_BT_DRAIN, g_fake_runtime.calls[2]);
    TEST_ASSERT_EQUAL_INT(FAKE_CALL_BT_CLOSE, g_fake_runtime.calls[3]);
}

void test_card_bt_manual_async_open_completion_is_bounded(void)
{
    fake_bt_snapshot_t snapshot;
    acmf_hw_config_t hw = {0};
    acmf_handle_t *handle;

    TEST_ASSERT_EQUAL_INT(0, acmf_bt_set_profile(ACMF_BT_PROFILE_A2DP));
    TEST_ASSERT_NOT_NULL(register_bt_card(ACMF_CAP_OUTPUT));
    fake_bt_set_auto_complete(false);
    TEST_ASSERT_TRUE(begin_async_open(ACMF_CAP_OUTPUT, &s_a2dp_format));
    TEST_ASSERT_TRUE(fake_bt_wait_for_open_calls(1, 500));
    fake_bt_complete_open(32000, 1);
    handle = finish_async_open();
    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_get_hw_config(handle, &hw));
    TEST_ASSERT_EQUAL_UINT32(32000, hw.sample_rate);
    TEST_ASSERT_EQUAL_UINT8(1, hw.channels);
    TEST_ASSERT_TRUE(fake_bt_get_snapshot(&snapshot));
    TEST_ASSERT_TRUE(snapshot.open_callback_registered);
    TEST_ASSERT_EQUAL_UINT(0, snapshot.callbacks_inflight);
}

void test_card_bt_stopped_synchronous_open_does_not_create_handle(void)
{
    fake_bt_snapshot_t snapshot;

    TEST_ASSERT_EQUAL_INT(0, acmf_bt_set_profile(ACMF_BT_PROFILE_A2DP));
    TEST_ASSERT_NOT_NULL(register_bt_card(ACMF_CAP_OUTPUT));
    fake_bt_set_auto_complete(false);
    TEST_ASSERT_TRUE(begin_async_open(ACMF_CAP_OUTPUT, &s_a2dp_format));
    TEST_ASSERT_TRUE(fake_bt_wait_for_open_calls(1, 500));

    TEST_ASSERT_EQUAL_INT(0, acmf_bt_stop_stream());
    TEST_ASSERT_NULL(finish_async_open());
    TEST_ASSERT_TRUE(fake_bt_get_snapshot(&snapshot));
    TEST_ASSERT_EQUAL_UINT(1, snapshot.abort_calls);
    TEST_ASSERT_FALSE(snapshot.profile_open);
}

void test_card_bt_canceled_sync_waiter_cannot_consume_next_prepare(void)
{
    acmf_handle_t *stale_handle;

    s_prepare_complete_calls = 0U;
    s_prepare_complete_generation = 0U;
    TEST_ASSERT_EQUAL_INT(0, acmf_bt_set_profile(ACMF_BT_PROFILE_A2DP));
    TEST_ASSERT_NOT_NULL(register_bt_card(ACMF_CAP_OUTPUT));
    fake_bt_set_auto_complete(false);
    TEST_ASSERT_TRUE(begin_async_open(ACMF_CAP_OUTPUT, &s_a2dp_format));
    TEST_ASSERT_TRUE(fake_bt_wait_for_open_calls(1, 500));

    TEST_ASSERT_EQUAL_INT(0, acmf_bt_stop_stream());
    TEST_ASSERT_EQUAL_INT(
        ACMF_BT_PREPARE_PENDING,
        acmf_card_bt_prepare_a2dp_async(77U, card_prepare_complete, NULL));
    fake_bt_complete_open(48000, 2);

    stale_handle = finish_async_open();
    TEST_ASSERT_NULL(stale_handle);
    TEST_ASSERT_EQUAL_UINT(1, s_prepare_complete_calls);
    TEST_ASSERT_EQUAL_UINT32(77U, s_prepare_complete_generation);
}

void test_card_bt_open_and_allocation_failures_clean_resources(void)
{
    acmf_handle_t *handle;

    TEST_ASSERT_EQUAL_INT(0, acmf_bt_set_profile(ACMF_BT_PROFILE_A2DP));
    TEST_ASSERT_NOT_NULL(register_bt_card(ACMF_CAP_OUTPUT));
    fake_bt_set_open_result(BT_AUDIO_ERR_INTERFACE_FAILED);
    TEST_ASSERT_NULL(acmf_adapter_track_handle(acmf_handle_open(
        "bluetooth", ACMF_CAP_OUTPUT, &s_a2dp_format)));

    fake_bt_reset();
    TEST_ASSERT_EQUAL_INT(0, acmf_bt_set_profile(ACMF_BT_PROFILE_HFP));
    for (int allocation_index = 1; allocation_index <= 5;
         ++allocation_index) {
        fake_runtime_fail_allocation(allocation_index);
        handle = acmf_handle_open("bluetooth", ACMF_CAP_INPUT,
                                  &s_hfp_format);
        TEST_ASSERT_NULL(handle);
    }
    fake_runtime_fail_allocation(-1);
}

void test_card_bt_playback_error_and_drain_error_paths(void)
{
    const int16_t samples[] = {7, 8};
    fake_bt_snapshot_t snapshot;
    acmf_handle_t *handle;

    TEST_ASSERT_EQUAL_INT(0, acmf_bt_set_profile(ACMF_BT_PROFILE_A2DP));
    handle = open_bt(ACMF_CAP_OUTPUT, &s_a2dp_format);
    TEST_ASSERT_NOT_NULL(handle);
    fake_bt_set_write_result(-EIO);
    TEST_ASSERT_EQUAL_INT(-EIO, acmf_handle_write(handle, samples, 2));
    fake_bt_set_drain_result(BT_AUDIO_ERR_TIMEOUT);
    TEST_ASSERT_EQUAL_INT(0, acmf_adapter_close_handle(handle));
    TEST_ASSERT_TRUE(fake_bt_get_snapshot(&snapshot));
    TEST_ASSERT_EQUAL_UINT(1, snapshot.drain_calls);
    TEST_ASSERT_EQUAL_UINT(1, snapshot.close_calls);
}

void test_card_bt_stopped_profile_gates_subsequent_writes(void)
{
    const int16_t samples[] = {1, 2, 3, 4};
    fake_bt_snapshot_t snapshot;
    acmf_handle_t *handle;

    TEST_ASSERT_EQUAL_INT(0, acmf_bt_set_profile(ACMF_BT_PROFILE_A2DP));
    handle = open_bt(ACMF_CAP_OUTPUT, &s_a2dp_format);
    TEST_ASSERT_NOT_NULL(handle);

    /* A remote pause/stop returns the virtual profile to IDLE while the
     * ACMF handle may remain alive until routing is reevaluated. */
    TEST_ASSERT_EQUAL_INT(BT_AUDIO_OK, vintf_profile_close());
    TEST_ASSERT_EQUAL_INT(-EAGAIN, acmf_handle_write(handle, samples, 4));
    TEST_ASSERT_EQUAL_INT(-EAGAIN, acmf_handle_write(handle, samples, 4));

    TEST_ASSERT_TRUE(fake_bt_get_snapshot(&snapshot));
    TEST_ASSERT_EQUAL_UINT(0, snapshot.write_calls);
}

void test_card_bt_hfp_open_timeout_closes_and_releases_resources(void)
{
    const size_t allocations_before = g_fake_runtime.outstanding_allocations;
    const size_t semaphores_before = g_fake_runtime.live_semaphores;
    fake_bt_snapshot_t snapshot;

    TEST_ASSERT_EQUAL_INT(0, acmf_bt_set_profile(ACMF_BT_PROFILE_HFP));
    TEST_ASSERT_NOT_NULL(register_bt_card(ACMF_CAP_INPUT | ACMF_CAP_OUTPUT));
    fake_bt_set_auto_complete(false);
    TEST_ASSERT_NULL(acmf_adapter_track_handle(acmf_handle_open(
        "bluetooth", ACMF_CAP_INPUT, &s_hfp_format)));
    TEST_ASSERT_TRUE(fake_bt_get_snapshot(&snapshot));
    TEST_ASSERT_EQUAL_UINT(1, snapshot.open_calls);
    TEST_ASSERT_EQUAL_UINT(1, snapshot.abort_calls);
    TEST_ASSERT_GREATER_THAN_UINT32(0, snapshot.abort_timeout_ms);
    TEST_ASSERT_LESS_OR_EQUAL_UINT32(5000, snapshot.abort_timeout_ms);
    TEST_ASSERT_EQUAL_UINT(0, snapshot.close_calls);
    TEST_ASSERT_FALSE(snapshot.profile_open);
    TEST_ASSERT_FALSE(snapshot.open_callback_registered);
    TEST_ASSERT_FALSE(snapshot.capture_callback_registered);
    TEST_ASSERT_EQUAL_UINT64(allocations_before,
                             g_fake_runtime.outstanding_allocations);
    TEST_ASSERT_EQUAL_UINT64(semaphores_before,
                             g_fake_runtime.live_semaphores);
}

void test_card_bt_hfp_inject_reads_and_delivers_mic_without_echo(void)
{
    const int16_t samples[] = {11, 12, -13, 14};
    int16_t output[4] = {0};
    fake_bt_snapshot_t snapshot;
    acmf_handle_t *handle;

    memset(&s_capture_fixture, 0, sizeof(s_capture_fixture));
    TEST_ASSERT_EQUAL_INT(0, acmf_bt_set_profile(ACMF_BT_PROFILE_HFP));
    fake_bt_set_auto_format(8000, 1);
    handle = open_bt(ACMF_CAP_INPUT | ACMF_CAP_OUTPUT, &s_hfp_format);
    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_capture_register(
                                 handle, capture_callback,
                                 &s_capture_fixture));
    TEST_ASSERT_TRUE(inject_hfp_from_thread(samples, 4));
    TEST_ASSERT_EQUAL_INT(4, acmf_handle_read(handle, output, 4, 0));
    TEST_ASSERT_EQUAL_INT16_ARRAY(samples, output, 4);
    TEST_ASSERT_EQUAL_UINT(1, s_capture_fixture.calls);
    TEST_ASSERT_EQUAL_INT(4, s_capture_fixture.mic_samples);
    TEST_ASSERT_EQUAL_INT(0, s_capture_fixture.echo_samples);
    TEST_ASSERT_EQUAL_INT16_ARRAY(samples, s_capture_fixture.mic, 4);
    TEST_ASSERT_TRUE(fake_bt_get_snapshot(&snapshot));
    TEST_ASSERT_EQUAL_INT(VINTF_PROFILE_CAPTURE, snapshot.profile);
    TEST_ASSERT_TRUE(snapshot.capture_callback_registered);
    TEST_ASSERT_NOT_NULL(snapshot.capture_user_data);
}

void test_card_bt_hfp_ring_wrap_full_and_empty_timeout(void)
{
    static int16_t first[3000];
    static int16_t second[500];
    static int16_t overflow[4000];
    static int16_t output[3200];
    acmf_handle_t *handle;

    for (int i = 0; i < 3000; ++i) first[i] = (int16_t)i;
    for (int i = 0; i < 500; ++i) second[i] = (int16_t)(3000 + i);
    for (int i = 0; i < 4000; ++i) overflow[i] = (int16_t)(-i);

    TEST_ASSERT_EQUAL_INT(0, acmf_bt_set_profile(ACMF_BT_PROFILE_HFP));
    handle = open_bt(ACMF_CAP_INPUT | ACMF_CAP_OUTPUT, &s_hfp_format);
    TEST_ASSERT_NOT_NULL(handle);
    fake_bt_inject_hfp(first, 3000);
    TEST_ASSERT_EQUAL_INT(2900, acmf_handle_read(handle, output, 2900, 0));
    TEST_ASSERT_EQUAL_INT16_ARRAY(first, output, 2900);
    fake_bt_inject_hfp(second, 500);
    TEST_ASSERT_EQUAL_INT(600, acmf_handle_read(handle, output, 600, 0));
    TEST_ASSERT_EQUAL_INT16_ARRAY(&first[2900], output, 100);
    TEST_ASSERT_EQUAL_INT16_ARRAY(second, &output[100], 500);
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_read(handle, output, 1, 1));

    fake_bt_inject_hfp(overflow, 4000);
    TEST_ASSERT_EQUAL_INT(3199, acmf_handle_read(handle, output, 3200, 0));
    TEST_ASSERT_EQUAL_INT16_ARRAY(overflow, output, 3199);
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_read(handle, output, 1, 0));
}

void test_card_bt_profile_switch_reopens_and_updates_format(void)
{
    fake_bt_snapshot_t snapshot;
    acmf_hw_config_t hw = {0};
    acmf_handle_t *handle;
    acmf_handle_t *hfp_handle;
    acmf_handle_t *a2dp_handle;

    TEST_ASSERT_EQUAL_INT(0, acmf_bt_set_profile(ACMF_BT_PROFILE_A2DP));
    handle = open_bt(ACMF_CAP_OUTPUT, &s_a2dp_format);
    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(0, acmf_bt_set_profile(ACMF_BT_PROFILE_HFP));
    fake_bt_set_auto_format(16000, 1);
    hfp_handle = acmf_adapter_track_handle(acmf_handle_open(
        "bluetooth", ACMF_CAP_OUTPUT, &s_hfp_format));
    TEST_ASSERT_NOT_NULL(hfp_handle);
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_get_hw_config(hfp_handle, &hw));
    TEST_ASSERT_EQUAL_UINT32(16000, hw.sample_rate);
    TEST_ASSERT_EQUAL_UINT8(1, hw.channels);
    TEST_ASSERT_TRUE(fake_bt_get_snapshot(&snapshot));
    TEST_ASSERT_EQUAL_UINT(2, snapshot.open_calls);
    TEST_ASSERT_EQUAL_UINT(1, snapshot.close_calls);
    TEST_ASSERT_EQUAL_INT(VINTF_PROFILE_CAPTURE, snapshot.profile);

    TEST_ASSERT_EQUAL_INT(0, acmf_bt_set_profile(ACMF_BT_PROFILE_A2DP));
    fake_bt_set_auto_format(48000, 2);
    a2dp_handle = acmf_adapter_track_handle(acmf_handle_open(
        "bluetooth", ACMF_CAP_OUTPUT, &s_a2dp_format));
    TEST_ASSERT_NOT_NULL(a2dp_handle);
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_get_hw_config(a2dp_handle, &hw));
    TEST_ASSERT_EQUAL_UINT32(48000, hw.sample_rate);
    TEST_ASSERT_EQUAL_UINT8(2, hw.channels);
    TEST_ASSERT_TRUE(fake_bt_get_snapshot(&snapshot));
    TEST_ASSERT_EQUAL_UINT(3, snapshot.open_calls);
    TEST_ASSERT_EQUAL_UINT(2, snapshot.close_calls);
    TEST_ASSERT_EQUAL_INT(VINTF_PROFILE_PLAYBACK, snapshot.profile);
}

void test_card_bt_fallback_formats_and_a2dp_capture_rejection(void)
{
    acmf_hw_config_t hw = {0};
    acmf_handle_t *handle;

    TEST_ASSERT_EQUAL_INT(0, acmf_bt_set_profile(ACMF_BT_PROFILE_A2DP));
    fake_bt_set_auto_format(0, 0);
    handle = open_bt(ACMF_CAP_OUTPUT, &s_a2dp_format);
    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_get_hw_config(handle, &hw));
    TEST_ASSERT_EQUAL_UINT32(48000, hw.sample_rate);
    TEST_ASSERT_EQUAL_UINT8(2, hw.channels);
    TEST_ASSERT_EQUAL_INT(-ENOTSUP, acmf_handle_capture_register(
                                           handle, capture_callback,
                                           &s_capture_fixture));
}

void test_card_bt_a2dp_seek_discards_without_changing_remote_volume(void)
{
    fake_bt_snapshot_t snapshot;
    acmf_handle_t *handle;
    uint8_t volume_before;
    uint8_t volume_after;

    TEST_ASSERT_EQUAL_INT(0, acmf_bt_set_profile(ACMF_BT_PROFILE_A2DP));
    handle = open_bt(ACMF_CAP_OUTPUT, &s_a2dp_format);
    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(BT_AUDIO_OK, vintf_get_volume(&volume_before));

    TEST_ASSERT_EQUAL_INT(0, acmf_handle_reset_output(handle, 10U));
    TEST_ASSERT_EQUAL_INT(BT_AUDIO_OK, vintf_get_volume(&volume_after));
    TEST_ASSERT_TRUE(fake_bt_get_snapshot(&snapshot));
    TEST_ASSERT_EQUAL_UINT(1, snapshot.discard_calls);
    TEST_ASSERT_EQUAL_UINT32(500U, snapshot.discard_timeout_ms);
    TEST_ASSERT_EQUAL_UINT(0, snapshot.drain_calls);
    TEST_ASSERT_EQUAL_UINT(0, snapshot.close_calls);
    TEST_ASSERT_EQUAL_UINT(0, snapshot.set_volume_calls);
    TEST_ASSERT_EQUAL_UINT8(volume_before, volume_after);
    TEST_ASSERT_TRUE(snapshot.profile_open);
}

void test_card_bt_reset_propagates_discard_error_and_rejects_hfp(void)
{
    fake_bt_snapshot_t snapshot;
    acmf_handle_t *handle;

    TEST_ASSERT_EQUAL_INT(0, acmf_bt_set_profile(ACMF_BT_PROFILE_A2DP));
    handle = open_bt(ACMF_CAP_OUTPUT, &s_a2dp_format);
    TEST_ASSERT_NOT_NULL(handle);
    fake_bt_set_discard_result(BT_AUDIO_ERR_TIMEOUT);
    TEST_ASSERT_EQUAL_INT(-ETIMEDOUT,
                          acmf_handle_reset_output(handle, 10U));

    TEST_ASSERT_EQUAL_INT(0, acmf_bt_set_profile(ACMF_BT_PROFILE_HFP));
    TEST_ASSERT_EQUAL_INT(-ENOTSUP,
                          acmf_handle_reset_output(handle, 10U));
    TEST_ASSERT_TRUE(fake_bt_get_snapshot(&snapshot));
    TEST_ASSERT_EQUAL_UINT(1, snapshot.discard_calls);
}

void run_card_bt_tests(void)
{
    RUN_TEST(test_card_bt_a2dp_open_negotiates_encode_write_drain_and_close);
    RUN_TEST(test_card_bt_manual_async_open_completion_is_bounded);
    RUN_TEST(test_card_bt_stopped_synchronous_open_does_not_create_handle);
    RUN_TEST(test_card_bt_canceled_sync_waiter_cannot_consume_next_prepare);
    RUN_TEST(test_card_bt_open_and_allocation_failures_clean_resources);
    RUN_TEST(test_card_bt_playback_error_and_drain_error_paths);
    RUN_TEST(test_card_bt_stopped_profile_gates_subsequent_writes);
    RUN_TEST(test_card_bt_hfp_open_timeout_closes_and_releases_resources);
    RUN_TEST(test_card_bt_hfp_inject_reads_and_delivers_mic_without_echo);
    RUN_TEST(test_card_bt_hfp_ring_wrap_full_and_empty_timeout);
    RUN_TEST(test_card_bt_profile_switch_rejects_active_write_transactionally);
    RUN_TEST(test_card_bt_profile_switch_does_not_commit_when_rebuild_fails);
    RUN_TEST(test_card_bt_profile_switch_rollback_failure_blocks_pcm_io);
    RUN_TEST(test_card_bt_rollback_error_blocks_capture_until_recovered);
    RUN_TEST(test_card_bt_profile_switch_reopens_and_updates_format);
    RUN_TEST(test_card_bt_fallback_formats_and_a2dp_capture_rejection);
    RUN_TEST(test_card_bt_a2dp_seek_discards_without_changing_remote_volume);
    RUN_TEST(test_card_bt_reset_propagates_discard_error_and_rejects_hfp);
}
