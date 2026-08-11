#include "lisa_audio.h"

#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <string.h>
#include <time.h>

#include "fake_runtime.h"

typedef struct {
    fake_lisa_audio_snapshot_t snapshot;
    int register_result;
    int unregister_result;
    int record_config_result;
    int record_channel_gain_result;
    int record_start_result;
    int record_stop_result;
    int phase_result;
    int status_result;
    int config_result;
    int start_result;
    int stop_result;
    int set_gain_result;
    int write_result;
    int flush_result;
    lisa_audio_callback_t callback;
    void *callback_arg;
    unsigned int callbacks_in_flight;
} fake_audio_state_t;

static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_idle = PTHREAD_COND_INITIALIZER;
static fake_audio_state_t s_state;

static void record_op(fake_lisa_audio_op_t op)
{
    if (s_state.snapshot.op_count < FAKE_LISA_AUDIO_OPS_MAX) {
        s_state.snapshot.ops[s_state.snapshot.op_count++] = op;
    }
}

static struct timespec deadline_after(unsigned int timeout_ms)
{
    struct timespec deadline = {0};

    (void)clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += (time_t)(timeout_ms / 1000U);
    deadline.tv_nsec += (long)(timeout_ms % 1000U) * 1000000L;
    if (deadline.tv_nsec >= 1000000000L) {
        deadline.tv_sec++;
        deadline.tv_nsec -= 1000000000L;
    }
    return deadline;
}

void fake_lisa_audio_reset(void)
{
    lisa_audio_callback_t callback;
    void *callback_arg;
    unsigned int callbacks_in_flight;

    pthread_mutex_lock(&s_lock);
    callback = s_state.callback;
    callback_arg = s_state.callback_arg;
    callbacks_in_flight = s_state.callbacks_in_flight;
    memset(&s_state, 0, sizeof(s_state));
    s_state.callback = callback;
    s_state.callback_arg = callback_arg;
    s_state.callbacks_in_flight = callbacks_in_flight;
    s_state.snapshot.callback_registered = callback != NULL;
    s_state.snapshot.status = LISA_AUDIO_STATUS_IDLE;
    s_state.write_result = INT_MAX;
    pthread_mutex_unlock(&s_lock);
}

void fake_lisa_audio_set_register_result(int result)
{
    pthread_mutex_lock(&s_lock);
    s_state.register_result = result;
    pthread_mutex_unlock(&s_lock);
}

void fake_lisa_audio_set_unregister_result(int result)
{
    pthread_mutex_lock(&s_lock);
    s_state.unregister_result = result;
    pthread_mutex_unlock(&s_lock);
}

void fake_lisa_audio_set_record_config_result(int result)
{
    pthread_mutex_lock(&s_lock);
    s_state.record_config_result = result;
    pthread_mutex_unlock(&s_lock);
}

void fake_lisa_audio_set_record_channel_gain_result(int result)
{
    pthread_mutex_lock(&s_lock);
    s_state.record_channel_gain_result = result;
    pthread_mutex_unlock(&s_lock);
}

void fake_lisa_audio_set_record_start_result(int result)
{
    pthread_mutex_lock(&s_lock);
    s_state.record_start_result = result;
    pthread_mutex_unlock(&s_lock);
}

void fake_lisa_audio_set_record_stop_result(int result)
{
    pthread_mutex_lock(&s_lock);
    s_state.record_stop_result = result;
    pthread_mutex_unlock(&s_lock);
}

void fake_lisa_audio_set_phase_result(int result)
{
    pthread_mutex_lock(&s_lock);
    s_state.phase_result = result;
    pthread_mutex_unlock(&s_lock);
}

void fake_lisa_audio_set_status(lisa_audio_status_t status, int result)
{
    pthread_mutex_lock(&s_lock);
    s_state.snapshot.status = status;
    s_state.status_result = result;
    pthread_mutex_unlock(&s_lock);
}

void fake_lisa_audio_set_config_result(int result)
{
    pthread_mutex_lock(&s_lock);
    s_state.config_result = result;
    pthread_mutex_unlock(&s_lock);
}

void fake_lisa_audio_set_start_result(int result)
{
    pthread_mutex_lock(&s_lock);
    s_state.start_result = result;
    pthread_mutex_unlock(&s_lock);
}

void fake_lisa_audio_set_stop_result(int result)
{
    pthread_mutex_lock(&s_lock);
    s_state.stop_result = result;
    pthread_mutex_unlock(&s_lock);
}

void fake_lisa_audio_set_gain_result(int result)
{
    pthread_mutex_lock(&s_lock);
    s_state.set_gain_result = result;
    pthread_mutex_unlock(&s_lock);
}

void fake_lisa_audio_set_write_result(int result)
{
    pthread_mutex_lock(&s_lock);
    s_state.write_result = result;
    pthread_mutex_unlock(&s_lock);
}

void fake_lisa_audio_set_flush_result(int result)
{
    pthread_mutex_lock(&s_lock);
    s_state.flush_result = result;
    pthread_mutex_unlock(&s_lock);
}

int lisa_audio_register_callback(lisa_device_t *dev,
                                 lisa_audio_callback_t callback,
                                 void *user_data)
{
    int result;

    if (dev == NULL || callback == NULL) {
        return LISA_DEVICE_ERR_INVALID;
    }
    pthread_mutex_lock(&s_lock);
    record_op(FAKE_LISA_AUDIO_OP_CALLBACK_REGISTER);
    s_state.snapshot.register_calls++;
    result = s_state.register_result;
    if (result == 0) {
        s_state.callback = callback;
        s_state.callback_arg = user_data;
        s_state.snapshot.callback_registered = true;
    }
    pthread_mutex_unlock(&s_lock);
    return result;
}

int lisa_audio_unregister_callback(lisa_device_t *dev,
                                   lisa_audio_callback_t callback)
{
    int result;

    if (dev == NULL || callback == NULL) {
        return LISA_DEVICE_ERR_INVALID;
    }
    pthread_mutex_lock(&s_lock);
    record_op(FAKE_LISA_AUDIO_OP_CALLBACK_UNREGISTER);
    s_state.snapshot.unregister_calls++;
    result = s_state.unregister_result;
    if (result == 0 && callback == s_state.callback) {
        s_state.callback = NULL;
        s_state.callback_arg = NULL;
        s_state.snapshot.callback_registered = false;
    }
    pthread_mutex_unlock(&s_lock);
    return result;
}

int lisa_audio_record_config(lisa_device_t *dev,
                             const lisa_audio_record_config_t *config)
{
    int result;

    if (dev == NULL || config == NULL) {
        return LISA_DEVICE_ERR_INVALID;
    }
    pthread_mutex_lock(&s_lock);
    record_op(FAKE_LISA_AUDIO_OP_RECORD_CONFIG);
    s_state.snapshot.record_config_calls++;
    s_state.snapshot.record_config = *config;
    result = s_state.record_config_result;
    pthread_mutex_unlock(&s_lock);
    return result;
}

int lisa_audio_record_set_channel_gain(
    lisa_device_t *dev,
    const lisa_audio_record_channel_gain_t *gain)
{
    int result;

    if (dev == NULL || gain == NULL) {
        return LISA_DEVICE_ERR_INVALID;
    }
    pthread_mutex_lock(&s_lock);
    record_op(FAKE_LISA_AUDIO_OP_RECORD_SET_CHANNEL_GAIN);
    s_state.snapshot.record_channel_gain_calls++;
    s_state.snapshot.record_channel_gain = *gain;
    result = s_state.record_channel_gain_result;
    pthread_mutex_unlock(&s_lock);
    return result;
}

int lisa_audio_record_start(lisa_device_t *dev)
{
    int result;

    if (dev == NULL) {
        return LISA_DEVICE_ERR_INVALID;
    }
    pthread_mutex_lock(&s_lock);
    record_op(FAKE_LISA_AUDIO_OP_RECORD_START);
    s_state.snapshot.record_start_calls++;
    result = s_state.record_start_result;
    if (result == LISA_DEVICE_OK) {
        s_state.snapshot.record_started = true;
    }
    pthread_mutex_unlock(&s_lock);
    return result;
}

int lisa_audio_record_stop(lisa_device_t *dev)
{
    int result;

    if (dev == NULL) {
        return LISA_DEVICE_ERR_INVALID;
    }
    pthread_mutex_lock(&s_lock);
    record_op(FAKE_LISA_AUDIO_OP_RECORD_STOP);
    s_state.snapshot.record_stop_calls++;
    result = s_state.record_stop_result;
    if (result == LISA_DEVICE_OK) {
        s_state.snapshot.record_started = false;
    }
    pthread_mutex_unlock(&s_lock);
    return result;
}

int lisa_audio_set_phase_compensation(
    lisa_device_t *dev,
    const lisa_audio_phase_compensation_t *compensation)
{
    int result;

    if (dev == NULL || compensation == NULL) {
        return LISA_DEVICE_ERR_INVALID;
    }
    pthread_mutex_lock(&s_lock);
    record_op(FAKE_LISA_AUDIO_OP_PHASE_COMPENSATION);
    s_state.snapshot.phase_calls++;
    s_state.snapshot.phase = *compensation;
    result = s_state.phase_result;
    pthread_mutex_unlock(&s_lock);
    return result;
}

int lisa_audio_ioctl(lisa_device_t *dev, uint8_t cmd, void *arg)
{
    int result;

    if (dev == NULL || cmd != LISA_AUDIO_IOCTL_PLAY_GET_STATUS || arg == NULL) {
        return LISA_DEVICE_ERR_INVALID;
    }
    pthread_mutex_lock(&s_lock);
    s_state.snapshot.status_calls++;
    result = s_state.status_result;
    if (result == 0) {
        *(lisa_audio_status_t *)arg = s_state.snapshot.status;
    }
    pthread_mutex_unlock(&s_lock);
    return result;
}

int lisa_audio_play_config(lisa_device_t *dev,
                           const lisa_audio_play_config_t *config)
{
    int result;

    if (dev == NULL || config == NULL) {
        return LISA_DEVICE_ERR_INVALID;
    }
    fake_runtime_record(FAKE_CALL_AUDIO_CONFIG);
    pthread_mutex_lock(&s_lock);
    record_op(FAKE_LISA_AUDIO_OP_CONFIG);
    s_state.snapshot.config_calls++;
    s_state.snapshot.config = *config;
    result = s_state.config_result;
    pthread_mutex_unlock(&s_lock);
    return result;
}

int lisa_audio_play_start(lisa_device_t *dev)
{
    int result;

    if (dev == NULL) {
        return LISA_DEVICE_ERR_INVALID;
    }
    fake_runtime_record(FAKE_CALL_AUDIO_START);
    pthread_mutex_lock(&s_lock);
    record_op(FAKE_LISA_AUDIO_OP_START);
    s_state.snapshot.start_calls++;
    result = s_state.start_result;
    if (result == LISA_DEVICE_OK) {
        s_state.snapshot.playback_started = true;
    }
    pthread_mutex_unlock(&s_lock);
    return result;
}

int lisa_audio_play_stop(lisa_device_t *dev)
{
    int result;

    if (dev == NULL) {
        return LISA_DEVICE_ERR_INVALID;
    }
    fake_runtime_record(FAKE_CALL_AUDIO_STOP);
    pthread_mutex_lock(&s_lock);
    record_op(FAKE_LISA_AUDIO_OP_STOP);
    s_state.snapshot.stop_calls++;
    result = s_state.stop_result;
    if (result == LISA_DEVICE_OK) {
        s_state.snapshot.playback_started = false;
    }
    pthread_mutex_unlock(&s_lock);
    return result;
}

int lisa_audio_play_set_gain(lisa_device_t *dev,
                             const lisa_audio_gain_t *gain)
{
    int result;

    if (dev == NULL || gain == NULL) {
        return LISA_DEVICE_ERR_INVALID;
    }
    pthread_mutex_lock(&s_lock);
    record_op(FAKE_LISA_AUDIO_OP_SET_GAIN);
    if (s_state.snapshot.set_gain_calls < FAKE_LISA_AUDIO_GAIN_HISTORY_MAX) {
        s_state.snapshot.gain_history[s_state.snapshot.set_gain_calls] = *gain;
    }
    s_state.snapshot.set_gain_calls++;
    result = s_state.set_gain_result;
    pthread_mutex_unlock(&s_lock);
    return result;
}

int lisa_audio_play_write(lisa_device_t *dev, const void *buffer,
                          uint32_t samples)
{
    int result;

    if (dev == NULL || buffer == NULL) {
        return LISA_DEVICE_ERR_INVALID;
    }
    fake_runtime_record(FAKE_CALL_AUDIO_WRITE);
    pthread_mutex_lock(&s_lock);
    record_op(FAKE_LISA_AUDIO_OP_WRITE);
    s_state.snapshot.write_calls++;
    s_state.snapshot.write_samples = samples;
    s_state.snapshot.write_bytes = (size_t)samples * sizeof(int16_t);
    if (samples > FAKE_LISA_AUDIO_WRITE_MAX_SAMPLES) {
        s_state.snapshot.write_overflow = true;
        result = LISA_DEVICE_ERR_OVERFLOW;
    } else {
        size_t bytes = (size_t)samples * sizeof(int16_t);
        memcpy(s_state.snapshot.write_data, buffer, bytes);
        if (s_state.snapshot.write_calls <= FAKE_LISA_AUDIO_OPS_MAX) {
            s_state.snapshot.write_lengths[s_state.snapshot.write_calls - 1U] = bytes;
        }
        if (bytes <= sizeof(s_state.snapshot.written_data) -
                     s_state.snapshot.written_bytes) {
            memcpy(&s_state.snapshot.written_data[s_state.snapshot.written_bytes],
                   buffer, bytes);
            s_state.snapshot.written_bytes += bytes;
        } else {
            s_state.snapshot.capture_overflow = true;
        }
        result = s_state.write_result == INT_MAX ? (int)samples :
                                                   s_state.write_result;
    }
    pthread_mutex_unlock(&s_lock);
    return result;
}

int lisa_audio_play_flush(lisa_device_t *dev)
{
    int result;

    if (dev == NULL) {
        return LISA_DEVICE_ERR_INVALID;
    }
    pthread_mutex_lock(&s_lock);
    record_op(FAKE_LISA_AUDIO_OP_FLUSH);
    s_state.snapshot.flush_calls++;
    result = s_state.flush_result;
    pthread_mutex_unlock(&s_lock);
    return result;
}

bool fake_lisa_audio_deliver(const int16_t *record, uint32_t record_samples,
                             const int16_t *echo, uint32_t echo_samples)
{
    lisa_audio_callback_t callback;
    void *callback_arg;
    lisa_audio_event_t event = {
        .record_buffer = record,
        .echo_buffer = echo,
        .record_samples = record_samples,
        .echo_samples = echo_samples,
    };

    pthread_mutex_lock(&s_lock);
    callback = s_state.callback;
    callback_arg = s_state.callback_arg;
    if (callback != NULL) {
        s_state.callbacks_in_flight++;
    }
    pthread_mutex_unlock(&s_lock);
    if (callback == NULL) {
        return false;
    }

    callback(&event, callback_arg);

    pthread_mutex_lock(&s_lock);
    s_state.callbacks_in_flight--;
    if (s_state.callbacks_in_flight == 0) {
        pthread_cond_broadcast(&s_idle);
    }
    pthread_mutex_unlock(&s_lock);
    return true;
}

bool fake_lisa_audio_wait_callbacks_idle(unsigned int timeout_ms)
{
    struct timespec deadline = deadline_after(timeout_ms);
    int result = 0;

    pthread_mutex_lock(&s_lock);
    while (s_state.callbacks_in_flight != 0 && result == 0) {
        result = pthread_cond_timedwait(&s_idle, &s_lock, &deadline);
    }
    bool idle = s_state.callbacks_in_flight == 0;
    pthread_mutex_unlock(&s_lock);
    return idle;
}

void fake_lisa_audio_clear_callback(void)
{
    pthread_mutex_lock(&s_lock);
    s_state.callback = NULL;
    s_state.callback_arg = NULL;
    s_state.snapshot.callback_registered = false;
    pthread_mutex_unlock(&s_lock);
}

void fake_lisa_audio_get_snapshot(fake_lisa_audio_snapshot_t *snapshot)
{
    if (snapshot == NULL) {
        return;
    }
    pthread_mutex_lock(&s_lock);
    *snapshot = s_state.snapshot;
    pthread_mutex_unlock(&s_lock);
}
