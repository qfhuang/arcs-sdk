#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <string.h>

#include "acmf.h"
#include "fake_card.h"
#include "unity.h"

#define CAPTURE_SAMPLES_MAX (CONFIG_ACMF_CAPTURE_BUF_SAMPLES * 4)

typedef struct {
    pthread_mutex_t mutex;
    int calls;
    int mic_samples;
    int echo_samples;
    int16_t mic[CAPTURE_SAMPLES_MAX];
    int16_t echo[CAPTURE_SAMPLES_MAX];
} capture_recorder_t;

typedef struct {
    int calls;
    int mic_samples;
    int echo_samples;
    int16_t mic[CAPTURE_SAMPLES_MAX];
    int16_t echo[CAPTURE_SAMPLES_MAX];
} capture_snapshot_t;

static const acmf_config_t s_capture_mono_16k = {
    .sample_rate = 16000,
    .channels = 1,
    .bits_per_sample = 16,
};

static const acmf_config_t s_capture_stereo_16k = {
    .sample_rate = 16000,
    .channels = 2,
    .bits_per_sample = 16,
};

static capture_recorder_t s_recorders[2];

bool acmf_core_track_handle(acmf_handle_t *handle);
void acmf_core_untrack_handle(acmf_handle_t *handle);
bool acmf_core_track_card(acmf_card_t *card);
void acmf_core_untrack_card(acmf_card_t *card);
bool acmf_core_track_fake(fake_card_t *fake);
void acmf_core_untrack_fake(fake_card_t *fake);
bool acmf_core_track_mutex(pthread_mutex_t *mutex);
void acmf_core_untrack_mutex(pthread_mutex_t *mutex);

static void tracked_fake_reset(fake_card_t *fake, const char *name,
                               uint32_t rate, uint8_t channels)
{
    bool reset = fake_card_try_reset(fake, name, ACMF_CAP_INPUT,
                                     rate, channels);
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

static acmf_handle_t *tracked_handle_open(const char *name,
                                          const acmf_config_t *format)
{
    acmf_handle_t *handle = acmf_handle_open(name, ACMF_CAP_INPUT, format);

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

static void capture_recorder_init(capture_recorder_t *recorder)
{
    int result;
    bool tracked;

    memset(recorder, 0, sizeof(*recorder));
    result = pthread_mutex_init(&recorder->mutex, NULL);
    tracked = result != 0 || acmf_core_track_mutex(&recorder->mutex);
    if (result == 0 && !tracked) {
        (void)pthread_mutex_destroy(&recorder->mutex);
    }
    TEST_ASSERT_EQUAL_INT(0, result);
    TEST_ASSERT_TRUE_MESSAGE(tracked, "recorder mutex tracker exhausted");
}

static void capture_recorder_deinit(capture_recorder_t *recorder)
{
    int result = pthread_mutex_destroy(&recorder->mutex);

    if (result == 0) {
        acmf_core_untrack_mutex(&recorder->mutex);
    }
    TEST_ASSERT_EQUAL_INT(0, result);
}

static void record_capture(const acmf_capture_event_t *event, void *user_data)
{
    capture_recorder_t *recorder = user_data;
    int mic_samples = event->mic_samples < CAPTURE_SAMPLES_MAX ?
                      event->mic_samples : CAPTURE_SAMPLES_MAX;
    int echo_samples = event->echo_samples < CAPTURE_SAMPLES_MAX ?
                       event->echo_samples : CAPTURE_SAMPLES_MAX;

    pthread_mutex_lock(&recorder->mutex);
    recorder->calls++;
    recorder->mic_samples = mic_samples;
    recorder->echo_samples = echo_samples;
    if (mic_samples > 0) {
        memcpy(recorder->mic, event->mic_data,
               (size_t)mic_samples * sizeof(recorder->mic[0]));
    }
    if (echo_samples > 0) {
        memcpy(recorder->echo, event->echo_data,
               (size_t)echo_samples * sizeof(recorder->echo[0]));
    }
    pthread_mutex_unlock(&recorder->mutex);
}

static capture_snapshot_t capture_snapshot(capture_recorder_t *recorder)
{
    capture_snapshot_t snapshot;

    pthread_mutex_lock(&recorder->mutex);
    snapshot.calls = recorder->calls;
    snapshot.mic_samples = recorder->mic_samples;
    snapshot.echo_samples = recorder->echo_samples;
    memcpy(snapshot.mic, recorder->mic, sizeof(snapshot.mic));
    memcpy(snapshot.echo, recorder->echo, sizeof(snapshot.echo));
    pthread_mutex_unlock(&recorder->mutex);
    return snapshot;
}

static acmf_card_t *register_capture_card(fake_card_t *fake, const char *name,
                                          uint32_t rate, uint8_t channels)
{
    tracked_fake_reset(fake, name, rate, channels);
    acmf_card_t *card = tracked_fake_register(fake);
    TEST_ASSERT_NOT_NULL(card);
    return card;
}

static void cleanup_capture(acmf_handle_t *handle, acmf_card_t *card,
                            fake_card_t *fake)
{
    if (handle != NULL) {
        TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(handle));
    }
    TEST_ASSERT_EQUAL_INT(0, tracked_card_unregister(card));
    TEST_ASSERT_TRUE(fake_card_wait_callbacks_idle(fake, 1000));
    TEST_ASSERT_TRUE(tracked_fake_deinit(fake));
}

void test_acmf_capture_multiple_handles_share_driver_callback(void)
{
    static const int16_t mic[] = {1, -2, 3};
    static const int16_t echo[] = {7, -8};
    static fake_card_t fake = {0};
    fake_card_snapshot_t card_state;
    capture_recorder_t *first_recorder = &s_recorders[0];
    capture_recorder_t *second_recorder = &s_recorders[1];
    capture_snapshot_t first_state;
    capture_snapshot_t second_state;
    acmf_card_t *card = register_capture_card(&fake, "capture-many",
                                               16000, 1);
    acmf_handle_t *first = tracked_handle_open("capture-many",
                                               &s_capture_mono_16k);
    acmf_handle_t *second = tracked_handle_open("capture-many",
                                                &s_capture_mono_16k);

    capture_recorder_init(first_recorder);
    capture_recorder_init(second_recorder);
    TEST_ASSERT_NOT_NULL(first);
    TEST_ASSERT_NOT_NULL(second);
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_capture_register(
                                 first, record_capture, first_recorder));
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_capture_register(
                                 second, record_capture, second_recorder));
    TEST_ASSERT_TRUE(fake_card_get_snapshot(&fake, &card_state));
    TEST_ASSERT_EQUAL_INT(1, card_state.set_capture_cb_calls);
    TEST_ASSERT_TRUE(card_state.capture_registered);

    fake_card_inject_capture(&fake, mic, 3, echo, 2);
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_capture_unregister(first));
    TEST_ASSERT_TRUE(fake_card_get_snapshot(&fake, &card_state));
    TEST_ASSERT_EQUAL_INT(1, card_state.set_capture_cb_calls);
    TEST_ASSERT_TRUE(card_state.capture_registered);
    fake_card_inject_capture(&fake, mic, 3, echo, 2);
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_capture_unregister(second));
    TEST_ASSERT_TRUE(fake_card_wait_callbacks_idle(&fake, 1000));
    TEST_ASSERT_TRUE(fake_card_get_snapshot(&fake, &card_state));
    first_state = capture_snapshot(first_recorder);
    second_state = capture_snapshot(second_recorder);

    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(second));
    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(first));
    TEST_ASSERT_EQUAL_INT(0, tracked_card_unregister(card));
    TEST_ASSERT_TRUE(tracked_fake_deinit(&fake));
    capture_recorder_deinit(second_recorder);
    capture_recorder_deinit(first_recorder);

    TEST_ASSERT_EQUAL_INT(2, card_state.set_capture_cb_calls);
    TEST_ASSERT_FALSE(card_state.capture_registered);
    TEST_ASSERT_EQUAL_INT(1, first_state.calls);
    TEST_ASSERT_EQUAL_INT(2, second_state.calls);
    TEST_ASSERT_EQUAL_INT(3, first_state.mic_samples);
    TEST_ASSERT_EQUAL_INT16_ARRAY(mic, first_state.mic, 3);
    TEST_ASSERT_EQUAL_INT(2, first_state.echo_samples);
    TEST_ASSERT_EQUAL_INT16_ARRAY(echo, first_state.echo, 2);
}

void test_acmf_capture_resamples_mic_and_forwards_echo(void)
{
    static const int16_t mic[] = {3, -5};
    static const int16_t expected_mic[] = {3, 3, -5, -5};
    static const int16_t echo[] = {10, 20};
    static fake_card_t fake = {0};
    capture_recorder_t *recorder = &s_recorders[0];
    capture_snapshot_t state;
    acmf_card_t *card = register_capture_card(&fake, "capture-rate", 8000, 1);
    acmf_handle_t *handle = tracked_handle_open("capture-rate",
                                                &s_capture_mono_16k);

    capture_recorder_init(recorder);
    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_capture_register(
                                 handle, record_capture, recorder));
    fake_card_inject_capture(&fake, mic, 2, echo, 2);
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_capture_unregister(handle));
    TEST_ASSERT_TRUE(fake_card_wait_callbacks_idle(&fake, 1000));
    state = capture_snapshot(recorder);
    cleanup_capture(handle, card, &fake);
    capture_recorder_deinit(recorder);

    TEST_ASSERT_EQUAL_INT(1, state.calls);
    TEST_ASSERT_EQUAL_INT(4, state.mic_samples);
    TEST_ASSERT_EQUAL_INT16_ARRAY(expected_mic, state.mic, 4);
    TEST_ASSERT_EQUAL_INT(2, state.echo_samples);
    TEST_ASSERT_EQUAL_INT16_ARRAY(echo, state.echo, 2);
}

void test_acmf_capture_converts_stereo_mic_to_mono(void)
{
    static const int16_t stereo_mic[] = {2, 4, -4, 2};
    static const int16_t expected_mic[] = {3, -1};
    static fake_card_t fake = {0};
    capture_recorder_t *recorder = &s_recorders[0];
    capture_snapshot_t state;
    acmf_card_t *card = register_capture_card(&fake, "capture-channels",
                                               16000, 2);
    acmf_handle_t *handle = tracked_handle_open("capture-channels",
                                                &s_capture_mono_16k);

    capture_recorder_init(recorder);
    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_capture_register(
                                 handle, record_capture, recorder));
    fake_card_inject_capture(&fake, stereo_mic, 4, NULL, 0);
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_capture_unregister(handle));
    TEST_ASSERT_TRUE(fake_card_wait_callbacks_idle(&fake, 1000));
    state = capture_snapshot(recorder);
    cleanup_capture(handle, card, &fake);
    capture_recorder_deinit(recorder);

    TEST_ASSERT_EQUAL_INT(1, state.calls);
    TEST_ASSERT_EQUAL_INT(2, state.mic_samples);
    TEST_ASSERT_EQUAL_INT16_ARRAY(expected_mic, state.mic, 2);
}

void test_acmf_capture_downmixes_before_resampling_and_preserves_echo(void)
{
    static const int16_t stereo_mic[] = {2, 4, -4, 2};
    static const int16_t expected_mic[] = {3, 3, -1, -1};
    static const int16_t echo[] = {9, -7};
    static fake_card_t fake = {0};
    capture_recorder_t *recorder = &s_recorders[0];
    capture_snapshot_t state;
    acmf_card_t *card = register_capture_card(&fake, "capture-channel-rate",
                                               8000, 2);
    acmf_handle_t *handle = tracked_handle_open("capture-channel-rate",
                                                &s_capture_mono_16k);

    capture_recorder_init(recorder);
    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_capture_register(
                                 handle, record_capture, recorder));
    fake_card_inject_capture(&fake, stereo_mic, 4, echo, 2);
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_capture_unregister(handle));
    TEST_ASSERT_TRUE(fake_card_wait_callbacks_idle(&fake, 1000));
    state = capture_snapshot(recorder);
    cleanup_capture(handle, card, &fake);
    capture_recorder_deinit(recorder);

    TEST_ASSERT_EQUAL_INT(1, state.calls);
    TEST_ASSERT_EQUAL_INT(4, state.mic_samples);
    TEST_ASSERT_EQUAL_INT16_ARRAY(expected_mic, state.mic, 4);
    TEST_ASSERT_EQUAL_INT(2, state.echo_samples);
    TEST_ASSERT_EQUAL_INT16_ARRAY(echo, state.echo, 2);
}

void test_acmf_capture_upmixes_mono_to_stereo(void)
{
    static const int16_t mono_mic[] = {3, -5};
    static const int16_t expected_mic[] = {3, 3, -5, -5};
    static fake_card_t fake = {0};
    capture_recorder_t *recorder = &s_recorders[0];
    capture_snapshot_t state;
    acmf_card_t *card = register_capture_card(&fake, "capture-upmix",
                                               16000, 1);
    acmf_handle_t *handle = tracked_handle_open("capture-upmix",
                                                &s_capture_stereo_16k);

    capture_recorder_init(recorder);
    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_capture_register(
                                 handle, record_capture, recorder));
    fake_card_inject_capture(&fake, mono_mic, 2, NULL, 0);
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_capture_unregister(handle));
    TEST_ASSERT_TRUE(fake_card_wait_callbacks_idle(&fake, 1000));
    state = capture_snapshot(recorder);
    cleanup_capture(handle, card, &fake);
    capture_recorder_deinit(recorder);

    TEST_ASSERT_EQUAL_INT(1, state.calls);
    TEST_ASSERT_EQUAL_INT(4, state.mic_samples);
    TEST_ASSERT_EQUAL_INT16_ARRAY(expected_mic, state.mic, 4);
}

void test_acmf_capture_resamples_stereo_channels_independently(void)
{
    static const int16_t stereo_mic[] = {1, 101, 2, 102};
    static const int16_t expected_mic[] = {
        1, 101, 1, 101, 2, 102, 2, 102,
    };
    static fake_card_t fake = {0};
    capture_recorder_t *recorder = &s_recorders[0];
    capture_snapshot_t state;
    acmf_card_t *card = register_capture_card(&fake, "capture-stereo-rate",
                                               8000, 2);
    acmf_handle_t *handle = tracked_handle_open("capture-stereo-rate",
                                                &s_capture_stereo_16k);

    capture_recorder_init(recorder);
    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_capture_register(
                                 handle, record_capture, recorder));
    fake_card_inject_capture(&fake, stereo_mic, 4, NULL, 0);
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_capture_unregister(handle));
    TEST_ASSERT_TRUE(fake_card_wait_callbacks_idle(&fake, 1000));
    state = capture_snapshot(recorder);
    cleanup_capture(handle, card, &fake);
    capture_recorder_deinit(recorder);

    TEST_ASSERT_EQUAL_INT(1, state.calls);
    TEST_ASSERT_EQUAL_INT(8, state.mic_samples);
    TEST_ASSERT_EQUAL_INT16_ARRAY(expected_mic, state.mic, 8);
}

void test_acmf_capture_handles_configured_boundary_without_dropping(void)
{
    static int16_t mono_mic[CONFIG_ACMF_CAPTURE_BUF_SAMPLES];
    static int16_t expected_mic[CAPTURE_SAMPLES_MAX];
    static fake_card_t fake = {0};
    capture_recorder_t *recorder = &s_recorders[0];
    capture_snapshot_t state;
    acmf_card_t *card = register_capture_card(&fake, "capture-boundary",
                                               8000, 1);
    acmf_handle_t *handle = tracked_handle_open("capture-boundary",
                                                &s_capture_stereo_16k);

    for (int i = 0; i < CONFIG_ACMF_CAPTURE_BUF_SAMPLES; ++i) {
        mono_mic[i] = (int16_t)(i - 17);
        for (int j = 0; j < 4; ++j) {
            expected_mic[i * 4 + j] = mono_mic[i];
        }
    }

    capture_recorder_init(recorder);
    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_capture_register(
                                 handle, record_capture, recorder));
    fake_card_inject_capture(&fake, mono_mic,
                             CONFIG_ACMF_CAPTURE_BUF_SAMPLES, NULL, 0);
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_capture_unregister(handle));
    TEST_ASSERT_TRUE(fake_card_wait_callbacks_idle(&fake, 1000));
    state = capture_snapshot(recorder);
    cleanup_capture(handle, card, &fake);
    capture_recorder_deinit(recorder);

    TEST_ASSERT_EQUAL_INT(1, state.calls);
    TEST_ASSERT_EQUAL_INT(CAPTURE_SAMPLES_MAX, state.mic_samples);
    TEST_ASSERT_EQUAL_INT16_ARRAY(expected_mic, state.mic,
                                  CAPTURE_SAMPLES_MAX);
}

void test_acmf_capture_validates_arguments_and_propagates_driver_failure(void)
{
    static fake_card_t fake = {0};
    fake_card_snapshot_t card_state;
    capture_recorder_t *recorder = &s_recorders[0];
    acmf_card_t *card = register_capture_card(&fake, "capture-errors",
                                               16000, 1);
    acmf_handle_t *handle = tracked_handle_open("capture-errors",
                                                &s_capture_mono_16k);

    capture_recorder_init(recorder);
    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(-EINVAL, acmf_handle_capture_register(
                                      NULL, record_capture, recorder));
    TEST_ASSERT_EQUAL_INT(-EINVAL,
                          acmf_handle_capture_register(handle, NULL, recorder));
    TEST_ASSERT_TRUE(fake_card_set_result(&fake,
                                          FAKE_CARD_SET_CAPTURE_CB_RESULT,
                                          -EIO));
    TEST_ASSERT_EQUAL_INT(-EIO, acmf_handle_capture_register(
                                   handle, record_capture, recorder));
    TEST_ASSERT_TRUE(fake_card_get_snapshot(&fake, &card_state));
    TEST_ASSERT_FALSE(card_state.capture_registered);
    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(handle));
    TEST_ASSERT_EQUAL_INT(-ENODEV, acmf_handle_capture_register(
                                     handle, record_capture, recorder));
    TEST_ASSERT_EQUAL_INT(-ENODEV,
                          acmf_handle_capture_unregister(handle));
    TEST_ASSERT_EQUAL_INT(0, tracked_card_unregister(card));
    TEST_ASSERT_TRUE(tracked_fake_deinit(&fake));
    capture_recorder_deinit(recorder);
}

void test_acmf_capture_close_removes_last_driver_callback(void)
{
    static fake_card_t fake = {0};
    fake_card_snapshot_t card_state;
    capture_recorder_t *recorder = &s_recorders[0];
    acmf_card_t *card = register_capture_card(&fake, "capture-close",
                                               16000, 1);
    acmf_handle_t *handle = tracked_handle_open("capture-close",
                                                &s_capture_mono_16k);

    capture_recorder_init(recorder);
    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_capture_register(
                                 handle, record_capture, recorder));
    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(handle));
    TEST_ASSERT_TRUE(fake_card_wait_callbacks_idle(&fake, 1000));
    TEST_ASSERT_TRUE(fake_card_get_snapshot(&fake, &card_state));
    TEST_ASSERT_EQUAL_INT(2, card_state.set_capture_cb_calls);
    TEST_ASSERT_FALSE(card_state.capture_registered);
    TEST_ASSERT_EQUAL_INT(0, tracked_card_unregister(card));
    TEST_ASSERT_TRUE(tracked_fake_deinit(&fake));
    capture_recorder_deinit(recorder);
}

void run_acmf_capture_tests(void)
{
    RUN_TEST(test_acmf_capture_multiple_handles_share_driver_callback);
    RUN_TEST(test_acmf_capture_resamples_mic_and_forwards_echo);
    RUN_TEST(test_acmf_capture_converts_stereo_mic_to_mono);
    RUN_TEST(test_acmf_capture_downmixes_before_resampling_and_preserves_echo);
    RUN_TEST(test_acmf_capture_upmixes_mono_to_stereo);
    RUN_TEST(test_acmf_capture_resamples_stereo_channels_independently);
    RUN_TEST(test_acmf_capture_handles_configured_boundary_without_dropping);
    RUN_TEST(test_acmf_capture_validates_arguments_and_propagates_driver_failure);
    RUN_TEST(test_acmf_capture_close_removes_last_driver_callback);
}
