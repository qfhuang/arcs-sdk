#include "tunner_audio_play.h"
#include "fake_tunner_api.h"

#include <limits.h>
#include <pthread.h>
#include <string.h>

#include "fake_runtime.h"

typedef struct {
    fake_tunner_snapshot_t snapshot;
    int init_result;
    int prepare_result;
    int write_result;
    int drain_result;
    int stop_result;
} fake_tunner_state_t;

static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static fake_tunner_state_t s_state = {
    .write_result = INT_MAX,
};

static void record_call(fake_tunner_op_t op, uint32_t arg0, uint32_t arg1)
{
    if (s_state.snapshot.history_count < FAKE_TUNNER_HISTORY_MAX) {
        fake_tunner_call_t *call =
            &s_state.snapshot.history[s_state.snapshot.history_count++];

        call->op = op;
        call->arg0 = arg0;
        call->arg1 = arg1;
    } else {
        s_state.snapshot.history_overflow = true;
    }
}

void fake_tunner_reset(void)
{
    pthread_mutex_lock(&s_lock);
    memset(&s_state, 0, sizeof(s_state));
    s_state.write_result = INT_MAX;
    pthread_mutex_unlock(&s_lock);
}

void fake_tunner_get_snapshot(fake_tunner_snapshot_t *snapshot)
{
    if (snapshot == NULL) {
        return;
    }
    pthread_mutex_lock(&s_lock);
    *snapshot = s_state.snapshot;
    pthread_mutex_unlock(&s_lock);
}

void fake_tunner_set_init_result(int result)
{
    pthread_mutex_lock(&s_lock);
    s_state.init_result = result;
    pthread_mutex_unlock(&s_lock);
}

void fake_tunner_set_prepare_result(int result)
{
    pthread_mutex_lock(&s_lock);
    s_state.prepare_result = result;
    pthread_mutex_unlock(&s_lock);
}

void fake_tunner_set_write_result(int result)
{
    pthread_mutex_lock(&s_lock);
    s_state.write_result = result;
    pthread_mutex_unlock(&s_lock);
}

void fake_tunner_set_drain_result(int result)
{
    pthread_mutex_lock(&s_lock);
    s_state.drain_result = result;
    pthread_mutex_unlock(&s_lock);
}

void fake_tunner_set_stop_result(int result)
{
    pthread_mutex_lock(&s_lock);
    s_state.stop_result = result;
    pthread_mutex_unlock(&s_lock);
}

int tunner_audio_play_init(void)
{
    int result;

    fake_runtime_record(FAKE_CALL_TUNER_INIT);
    pthread_mutex_lock(&s_lock);
    record_call(FAKE_TUNNER_OP_INIT, 0, 0);
    s_state.snapshot.init_calls++;
    result = s_state.init_result;
    if (result == 0) {
        s_state.snapshot.initialized = true;
        s_state.snapshot.prepared = false;
        s_state.snapshot.prepared_rate = 0;
    }
    pthread_mutex_unlock(&s_lock);
    return result;
}

bool tunner_audio_play_supports_sample_rate(uint32_t sample_rate)
{
    switch (sample_rate) {
    case 8000U:
    case 16000U:
    case 24000U:
    case 32000U:
    case 48000U:
        return true;
    default:
        return false;
    }
}

int tunner_audio_direct_prepare(uint32_t sample_rate)
{
    int result;

    fake_runtime_record(FAKE_CALL_TUNER_START);
    pthread_mutex_lock(&s_lock);
    record_call(FAKE_TUNNER_OP_PREPARE, sample_rate, 0);
    s_state.snapshot.prepare_calls++;
    s_state.snapshot.last_prepare_rate = sample_rate;
    result = s_state.prepare_result;
    if (!s_state.snapshot.initialized && result == 0) {
        result = -1;
    }
    s_state.snapshot.prepared = result == 0;
    s_state.snapshot.prepared_rate = result == 0 ? sample_rate : 0;
    pthread_mutex_unlock(&s_lock);
    return result;
}

int tunner_audio_direct_write(const void *data, uint32_t len,
                              uint32_t sample_rate)
{
    size_t copy_size = len;
    int result;

    fake_runtime_record(FAKE_CALL_TUNER_TX_SUBMIT);
    pthread_mutex_lock(&s_lock);
    record_call(FAKE_TUNNER_OP_WRITE, len, sample_rate);
    s_state.snapshot.write_calls++;
    s_state.snapshot.last_write_bytes = len;
    s_state.snapshot.last_write_rate = sample_rate;
    s_state.snapshot.write_overflow = len > FAKE_TUNNER_WRITE_DATA_MAX;
    if (copy_size > FAKE_TUNNER_WRITE_DATA_MAX) {
        copy_size = FAKE_TUNNER_WRITE_DATA_MAX;
    }
    s_state.snapshot.write_data_size = data == NULL ? 0U : copy_size;
    if (data != NULL && copy_size > 0U) {
        memcpy(s_state.snapshot.write_data, data, copy_size);
    }
    if (!s_state.snapshot.initialized || data == NULL || len == 0U) {
        s_state.snapshot.rejected_write_calls++;
        result = -1;
    } else {
        /* Real tunner_audio_direct_write() lines 1014-1041 attempts an
         * internal direct_prepare when stopped or rate-mismatched, and can
         * fall back to direct output if that prepare fails. Keep the adapter's
         * explicit prepare history separate while recording this valid path. */
        if (!s_state.snapshot.prepared ||
            s_state.snapshot.prepared_rate != sample_rate) {
            s_state.snapshot.write_auto_recovery_calls++;
        }
        result = s_state.write_result == INT_MAX ? (int)len :
                                                   s_state.write_result;
    }
    pthread_mutex_unlock(&s_lock);
    return result;
}

int tunner_audio_play_drain(uint32_t timeout_ms)
{
    int result;

    pthread_mutex_lock(&s_lock);
    record_call(FAKE_TUNNER_OP_DRAIN, timeout_ms, 0);
    s_state.snapshot.drain_calls++;
    s_state.snapshot.last_drain_timeout_ms = timeout_ms;
    result = s_state.drain_result;
    pthread_mutex_unlock(&s_lock);
    return result;
}

int tunner_audio_play_stop(void)
{
    int result;

    fake_runtime_record(FAKE_CALL_TUNER_STOP);
    pthread_mutex_lock(&s_lock);
    record_call(FAKE_TUNNER_OP_STOP, 0, 0);
    s_state.snapshot.stop_calls++;
    result = s_state.stop_result;
    if (result == 0) {
        s_state.snapshot.prepared = false;
        s_state.snapshot.prepared_rate = 0;
    }
    pthread_mutex_unlock(&s_lock);
    return result;
}

int tunner_audio_play_stop_sync(void)
{
    bool prepared;

    pthread_mutex_lock(&s_lock);
    prepared = s_state.snapshot.prepared;
    pthread_mutex_unlock(&s_lock);
    if (!prepared) {
        return 0;
    }

    return tunner_audio_play_stop();
}

int tunner_audio_play_reset_for_seek(uint32_t fade_ms)
{
    pthread_mutex_lock(&s_lock);
    record_call(FAKE_TUNNER_OP_RESET_FOR_SEEK, fade_ms, 0);
    s_state.snapshot.reset_for_seek_calls++;
    s_state.snapshot.last_reset_fade_ms = fade_ms;
    s_state.snapshot.prepared = false;
    s_state.snapshot.prepared_rate = 0;
    pthread_mutex_unlock(&s_lock);
    return 0;
}

void tunner_audio_play_deinit(void)
{
    pthread_mutex_lock(&s_lock);
    record_call(FAKE_TUNNER_OP_DEINIT, 0, 0);
    s_state.snapshot.deinit_calls++;
    s_state.snapshot.initialized = false;
    s_state.snapshot.prepared = false;
    s_state.snapshot.prepared_rate = 0;
    pthread_mutex_unlock(&s_lock);
}
