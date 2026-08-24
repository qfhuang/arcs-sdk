#include "bt_audio_interface_virtual.h"

#include "fake_runtime.h"

#include <errno.h>
#include <pthread.h>
#include <string.h>
#include <time.h>

typedef struct {
    pthread_mutex_t lock;
    pthread_cond_t cond;
    fake_bt_snapshot_t snapshot;
    int open_result;
    int next_open_result;
    bool has_next_open_result;
    int write_result;
    int drain_result;
    int discard_result;
    int encode_result;
    int abort_result;
    uint32_t auto_sample_rate;
    uint8_t auto_channels;
    bool auto_format_set;
    bool block_open;
    bool open_blocked;
    bool block_write;
    bool write_blocked;
    vintf_open_complete_callback_t open_callback;
    void *open_user_data;
    vintf_open_complete_callback_t stale_open_callback;
    void *stale_open_user_data;
    bt_audio_capture_callback_t capture_callback;
    void *capture_user_data;
    bool callbacks_enabled;
} fake_bt_state_t;

static fake_bt_state_t s_bt = {
    .lock = PTHREAD_MUTEX_INITIALIZER,
    .cond = PTHREAD_COND_INITIALIZER,
    .snapshot = {
        .auto_complete = true,
    },
    .open_result = BT_AUDIO_OK,
    .drain_result = BT_AUDIO_OK,
    .discard_result = BT_AUDIO_OK,
    .encode_result = BT_AUDIO_OK,
    .abort_result = BT_AUDIO_OK,
    .callbacks_enabled = true,
};

static bool make_deadline(struct timespec *deadline, uint32_t timeout_ms)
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

static void callback_finished(void)
{
    pthread_mutex_lock(&s_bt.lock);
    if (s_bt.snapshot.callbacks_inflight > 0U) {
        s_bt.snapshot.callbacks_inflight--;
    }
    pthread_cond_broadcast(&s_bt.cond);
    pthread_mutex_unlock(&s_bt.lock);
}

void fake_bt_reset(void)
{
    (void)fake_bt_disable_callbacks_and_wait(1000U);
    pthread_mutex_lock(&s_bt.lock);
    memset(&s_bt.snapshot, 0, sizeof(s_bt.snapshot));
    s_bt.snapshot.auto_complete = true;
    s_bt.snapshot.current_volume = 80U;
    s_bt.open_result = BT_AUDIO_OK;
    s_bt.next_open_result = BT_AUDIO_OK;
    s_bt.has_next_open_result = false;
    s_bt.write_result = 0;
    s_bt.drain_result = BT_AUDIO_OK;
    s_bt.discard_result = BT_AUDIO_OK;
    s_bt.encode_result = BT_AUDIO_OK;
    s_bt.abort_result = BT_AUDIO_OK;
    s_bt.auto_sample_rate = 0;
    s_bt.auto_channels = 0;
    s_bt.auto_format_set = false;
    s_bt.block_open = false;
    s_bt.open_blocked = false;
    s_bt.block_write = false;
    s_bt.write_blocked = false;
    s_bt.open_callback = NULL;
    s_bt.open_user_data = NULL;
    s_bt.stale_open_callback = NULL;
    s_bt.stale_open_user_data = NULL;
    s_bt.capture_callback = NULL;
    s_bt.capture_user_data = NULL;
    s_bt.callbacks_enabled = true;
    pthread_mutex_unlock(&s_bt.lock);
}

void fake_bt_complete_open(uint32_t sample_rate, uint8_t channels)
{
    vintf_open_complete_callback_t callback = NULL;
    void *user_data = NULL;
    bt_audio_format_t format = {
        .sample_rate = sample_rate,
        .channels = channels,
        .bits_per_sample = 16,
    };

    pthread_mutex_lock(&s_bt.lock);
    if (s_bt.callbacks_enabled && s_bt.open_callback != NULL) {
        callback = s_bt.open_callback;
        user_data = s_bt.open_user_data;
        s_bt.snapshot.callbacks_inflight++;
    }
    pthread_mutex_unlock(&s_bt.lock);
    if (callback != NULL) {
        callback(format, user_data);
        callback_finished();
    }
}

void fake_bt_complete_stale_open(uint32_t sample_rate, uint8_t channels)
{
    vintf_open_complete_callback_t callback = NULL;
    void *user_data = NULL;
    bt_audio_format_t format = {
        .sample_rate = sample_rate,
        .channels = channels,
        .bits_per_sample = 16,
    };

    pthread_mutex_lock(&s_bt.lock);
    if (s_bt.callbacks_enabled && s_bt.stale_open_callback != NULL) {
        callback = s_bt.stale_open_callback;
        user_data = s_bt.stale_open_user_data;
        s_bt.snapshot.callbacks_inflight++;
    }
    pthread_mutex_unlock(&s_bt.lock);
    if (callback != NULL) {
        callback(format, user_data);
        callback_finished();
    }
}

void fake_bt_inject_hfp(const int16_t *samples, size_t sample_count)
{
    bt_audio_capture_callback_t callback = NULL;
    void *user_data = NULL;

    if (samples == NULL || sample_count > SIZE_MAX / sizeof(*samples)) {
        return;
    }
    pthread_mutex_lock(&s_bt.lock);
    if (s_bt.callbacks_enabled && s_bt.capture_callback != NULL) {
        callback = s_bt.capture_callback;
        user_data = s_bt.capture_user_data;
        s_bt.snapshot.callbacks_inflight++;
    }
    pthread_mutex_unlock(&s_bt.lock);
    if (callback != NULL) {
        callback(samples, sample_count * sizeof(*samples), user_data);
        callback_finished();
    }
}

void fake_bt_set_open_result(int result)
{
    pthread_mutex_lock(&s_bt.lock);
    s_bt.open_result = result;
    pthread_mutex_unlock(&s_bt.lock);
}

void fake_bt_set_next_open_result(int result)
{
    pthread_mutex_lock(&s_bt.lock);
    s_bt.next_open_result = result;
    s_bt.has_next_open_result = true;
    pthread_mutex_unlock(&s_bt.lock);
}

void fake_bt_set_write_result(int result)
{
    pthread_mutex_lock(&s_bt.lock);
    s_bt.write_result = result;
    pthread_mutex_unlock(&s_bt.lock);
}

void fake_bt_set_drain_result(int result)
{
    pthread_mutex_lock(&s_bt.lock);
    s_bt.drain_result = result;
    pthread_mutex_unlock(&s_bt.lock);
}

void fake_bt_set_discard_result(int result)
{
    pthread_mutex_lock(&s_bt.lock);
    s_bt.discard_result = result;
    pthread_mutex_unlock(&s_bt.lock);
}

void fake_bt_set_encode_result(int result)
{
    pthread_mutex_lock(&s_bt.lock);
    s_bt.encode_result = result;
    pthread_mutex_unlock(&s_bt.lock);
}

void fake_bt_set_abort_result(int result)
{
    pthread_mutex_lock(&s_bt.lock);
    s_bt.abort_result = result;
    pthread_mutex_unlock(&s_bt.lock);
}

void fake_bt_set_auto_complete(bool enabled)
{
    pthread_mutex_lock(&s_bt.lock);
    s_bt.snapshot.auto_complete = enabled;
    pthread_mutex_unlock(&s_bt.lock);
}

void fake_bt_set_block_open(bool enabled)
{
    pthread_mutex_lock(&s_bt.lock);
    s_bt.block_open = enabled;
    pthread_cond_broadcast(&s_bt.cond);
    pthread_mutex_unlock(&s_bt.lock);
}

void fake_bt_set_block_write(bool enabled)
{
    pthread_mutex_lock(&s_bt.lock);
    s_bt.block_write = enabled;
    pthread_cond_broadcast(&s_bt.cond);
    pthread_mutex_unlock(&s_bt.lock);
}

void fake_bt_set_auto_format(uint32_t sample_rate, uint8_t channels)
{
    pthread_mutex_lock(&s_bt.lock);
    s_bt.auto_sample_rate = sample_rate;
    s_bt.auto_channels = channels;
    s_bt.auto_format_set = true;
    pthread_mutex_unlock(&s_bt.lock);
}

bool fake_bt_get_snapshot(fake_bt_snapshot_t *snapshot)
{
    if (snapshot == NULL) {
        return false;
    }
    pthread_mutex_lock(&s_bt.lock);
    *snapshot = s_bt.snapshot;
    pthread_mutex_unlock(&s_bt.lock);
    return true;
}

bool fake_bt_wait_for_open_calls(unsigned int count, uint32_t timeout_ms)
{
    struct timespec deadline;
    int result = 0;

    if (!make_deadline(&deadline, timeout_ms)) {
        return false;
    }
    pthread_mutex_lock(&s_bt.lock);
    while (s_bt.snapshot.open_calls < count && result == 0) {
        result = pthread_cond_timedwait(&s_bt.cond, &s_bt.lock, &deadline);
    }
    bool reached = s_bt.snapshot.open_calls >= count;
    pthread_mutex_unlock(&s_bt.lock);
    return reached;
}

bool fake_bt_wait_for_open_blocked(uint32_t timeout_ms)
{
    struct timespec deadline;
    int result = 0;

    if (!make_deadline(&deadline, timeout_ms)) {
        return false;
    }
    pthread_mutex_lock(&s_bt.lock);
    while (!s_bt.open_blocked && result == 0) {
        result = pthread_cond_timedwait(&s_bt.cond, &s_bt.lock, &deadline);
    }
    bool blocked = s_bt.open_blocked;
    pthread_mutex_unlock(&s_bt.lock);
    return blocked;
}

bool fake_bt_wait_for_write_blocked(uint32_t timeout_ms)
{
    struct timespec deadline;
    int result = 0;

    if (!make_deadline(&deadline, timeout_ms)) {
        return false;
    }
    pthread_mutex_lock(&s_bt.lock);
    while (!s_bt.write_blocked && result == 0) {
        result = pthread_cond_timedwait(&s_bt.cond, &s_bt.lock, &deadline);
    }
    bool blocked = s_bt.write_blocked;
    pthread_mutex_unlock(&s_bt.lock);
    return blocked;
}

bool fake_bt_disable_callbacks_and_wait(uint32_t timeout_ms)
{
    struct timespec deadline;
    int result = 0;

    if (!make_deadline(&deadline, timeout_ms)) {
        return false;
    }
    pthread_mutex_lock(&s_bt.lock);
    s_bt.callbacks_enabled = false;
    s_bt.open_callback = NULL;
    s_bt.capture_callback = NULL;
    s_bt.capture_user_data = NULL;
    s_bt.snapshot.open_callback_registered = false;
    s_bt.snapshot.capture_callback_registered = false;
    s_bt.snapshot.capture_user_data = NULL;
    while (s_bt.snapshot.callbacks_inflight != 0U && result == 0) {
        result = pthread_cond_timedwait(&s_bt.cond, &s_bt.lock, &deadline);
    }
    bool idle = s_bt.snapshot.callbacks_inflight == 0U;
    pthread_mutex_unlock(&s_bt.lock);
    return idle;
}

bt_audio_error_t vintf_init(void)
{
    return BT_AUDIO_OK;
}

bt_audio_error_t vintf_deinit(void)
{
    return BT_AUDIO_OK;
}

bt_audio_error_t vintf_profile_open(vintf_open_info_t *info)
{
    bool auto_complete = false;
    uint32_t sample_rate = 0;
    uint8_t channels = 0;
    int result;

    fake_runtime_record(FAKE_CALL_BT_OPEN);
    pthread_mutex_lock(&s_bt.lock);
    s_bt.snapshot.open_calls++;
    pthread_cond_broadcast(&s_bt.cond);
    result = s_bt.open_result;
    if (s_bt.has_next_open_result) {
        result = s_bt.next_open_result;
        s_bt.has_next_open_result = false;
    }
    if (info == NULL || result != BT_AUDIO_OK) {
        pthread_mutex_unlock(&s_bt.lock);
        return info == NULL ? BT_AUDIO_ERR_INVALID_PARAM :
                              (bt_audio_error_t)result;
    }
    s_bt.snapshot.profile = info->type;
    s_bt.snapshot.profile_open = true;
    s_bt.open_callback = info->open_complete_callback;
    s_bt.open_user_data = info->open_user_data;
    s_bt.capture_callback = info->audio_data_callback;
    s_bt.capture_user_data = info->user_data;
    s_bt.snapshot.open_callback_registered = s_bt.open_callback != NULL;
    s_bt.snapshot.capture_callback_registered = s_bt.capture_callback != NULL;
    s_bt.snapshot.capture_user_data = s_bt.capture_user_data;
    if (s_bt.block_open) {
        s_bt.open_blocked = true;
        pthread_cond_broadcast(&s_bt.cond);
        while (s_bt.block_open) {
            pthread_cond_wait(&s_bt.cond, &s_bt.lock);
        }
        s_bt.open_blocked = false;
    }
    auto_complete = s_bt.snapshot.auto_complete;
    if (s_bt.auto_format_set) {
        sample_rate = s_bt.auto_sample_rate;
        channels = s_bt.auto_channels;
    } else if (info->type == VINTF_PROFILE_CAPTURE) {
        sample_rate = 8000;
        channels = 1;
    } else {
        sample_rate = 48000;
        channels = 2;
    }
    pthread_mutex_unlock(&s_bt.lock);

    if (auto_complete) {
        fake_bt_complete_open(sample_rate, channels);
    }
    return BT_AUDIO_OK;
}

bt_audio_error_t vintf_profile_close(void)
{
    fake_runtime_record(FAKE_CALL_BT_CLOSE);
    pthread_mutex_lock(&s_bt.lock);
    s_bt.snapshot.close_calls++;
    s_bt.snapshot.profile_open = false;
    s_bt.open_callback = NULL;
    s_bt.open_user_data = NULL;
    s_bt.capture_callback = NULL;
    s_bt.capture_user_data = NULL;
    s_bt.snapshot.open_callback_registered = false;
    s_bt.snapshot.capture_callback_registered = false;
    s_bt.snapshot.capture_user_data = NULL;
    while (s_bt.snapshot.callbacks_inflight != 0U) {
        pthread_cond_wait(&s_bt.cond, &s_bt.lock);
    }
    pthread_mutex_unlock(&s_bt.lock);
    return BT_AUDIO_OK;
}

bt_audio_error_t vintf_profile_close_with_timeout(uint32_t timeout_ms)
{
    (void)timeout_ms;
    return vintf_profile_close();
}

bool vintf_profile_is_opened(void)
{
    bool opened;

    pthread_mutex_lock(&s_bt.lock);
    opened = s_bt.snapshot.profile_open;
    pthread_mutex_unlock(&s_bt.lock);
    return opened;
}

bt_audio_error_t vintf_profile_abort_open(uint32_t timeout_ms)
{
    int result;

    pthread_mutex_lock(&s_bt.lock);
    s_bt.snapshot.abort_calls++;
    s_bt.snapshot.abort_timeout_ms = timeout_ms;
    result = s_bt.abort_result;
    if (result != BT_AUDIO_OK) {
        pthread_mutex_unlock(&s_bt.lock);
        return (bt_audio_error_t)result;
    }
    s_bt.snapshot.profile_open = false;
    s_bt.stale_open_callback = s_bt.open_callback;
    s_bt.stale_open_user_data = s_bt.open_user_data;
    s_bt.open_callback = NULL;
    s_bt.open_user_data = NULL;
    s_bt.capture_callback = NULL;
    s_bt.capture_user_data = NULL;
    s_bt.snapshot.open_callback_registered = false;
    s_bt.snapshot.capture_callback_registered = false;
    s_bt.snapshot.capture_user_data = NULL;
    pthread_mutex_unlock(&s_bt.lock);
    return BT_AUDIO_OK;
}

int vintf_playback_write(const void *buffer, size_t size)
{
    int result;

    fake_runtime_record(FAKE_CALL_BT_WRITE);
    pthread_mutex_lock(&s_bt.lock);
    if (s_bt.block_write) {
        s_bt.write_blocked = true;
        pthread_cond_broadcast(&s_bt.cond);
        while (s_bt.block_write) {
            pthread_cond_wait(&s_bt.cond, &s_bt.lock);
        }
        s_bt.write_blocked = false;
    }
    s_bt.snapshot.write_calls++;
    s_bt.snapshot.write_size = size;
    if (buffer != NULL && size <= sizeof(s_bt.snapshot.write_data)) {
        memcpy(s_bt.snapshot.write_data, buffer, size);
    } else if (size > sizeof(s_bt.snapshot.write_data)) {
        s_bt.snapshot.write_size = 0;
    }
    result = s_bt.write_result;
    pthread_mutex_unlock(&s_bt.lock);
    return result;
}

bt_audio_error_t vintf_playback_drain(uint32_t timeout_ms)
{
    int result;

    fake_runtime_record(FAKE_CALL_BT_DRAIN);
    pthread_mutex_lock(&s_bt.lock);
    s_bt.snapshot.drain_calls++;
    s_bt.snapshot.drain_timeout_ms = timeout_ms;
    result = s_bt.drain_result;
    pthread_mutex_unlock(&s_bt.lock);
    return (bt_audio_error_t)result;
}

bt_audio_error_t vintf_playback_discard(uint32_t timeout_ms)
{
    int result;

    pthread_mutex_lock(&s_bt.lock);
    s_bt.snapshot.discard_calls++;
    s_bt.snapshot.discard_timeout_ms = timeout_ms;
    result = s_bt.discard_result;
    pthread_mutex_unlock(&s_bt.lock);
    return (bt_audio_error_t)result;
}

bt_audio_error_t bt_vintf_set_encode_mode(bool encode_pcm)
{
    int result;

    pthread_mutex_lock(&s_bt.lock);
    s_bt.snapshot.encode_mode_calls++;
    s_bt.snapshot.encode_pcm = encode_pcm;
    result = s_bt.encode_result;
    pthread_mutex_unlock(&s_bt.lock);
    return (bt_audio_error_t)result;
}

bt_audio_error_t bt_vintf_set_frame_params(uint32_t frame_duration_us,
                                           size_t frame_size_bytes)
{
    (void)frame_duration_us;
    (void)frame_size_bytes;
    return BT_AUDIO_OK;
}

bt_audio_error_t vintf_set_volume(uint8_t volume)
{
    pthread_mutex_lock(&s_bt.lock);
    s_bt.snapshot.set_volume_calls++;
    s_bt.snapshot.current_volume = volume;
    pthread_mutex_unlock(&s_bt.lock);
    return BT_AUDIO_OK;
}

bt_audio_error_t vintf_get_volume(uint8_t *volume)
{
    if (volume == NULL) {
        return BT_AUDIO_ERR_INVALID_PARAM;
    }
    pthread_mutex_lock(&s_bt.lock);
    *volume = s_bt.snapshot.current_volume;
    pthread_mutex_unlock(&s_bt.lock);
    return BT_AUDIO_OK;
}
