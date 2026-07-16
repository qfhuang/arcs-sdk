#include "test_tuner_support.h"

#include "acmf_test_support.h"
#include "fake_freertos.h"
#include "fake_runtime.h"
#include "lisa_audio.h"
#include "lisa_device.h"
#include "tuner/acomp_tuner.h"
#include "tunner_audio_play.h"

typedef struct {
    fake_acomp_tuner_operation_t operation;
    unsigned calls;
} acomp_wait_t;

typedef struct {
    unsigned calls;
    bool stop;
} audio_wait_t;

static bool acomp_calls_reached(void *ctx)
{
    const acomp_wait_t *wait = ctx;
    fake_acomp_tuner_state_t state;

    fake_acomp_tuner_get_state(&state);
    return state.call_count[wait->operation] >= wait->calls;
}

static bool audio_calls_reached(void *ctx)
{
    const audio_wait_t *wait = ctx;
    fake_lisa_audio_snapshot_t snapshot;

    fake_lisa_audio_get_snapshot(&snapshot);
    return (wait->stop ? snapshot.stop_calls : snapshot.write_calls) >= wait->calls;
}

void tuner_test_reset_fakes(void)
{
    fake_lisa_device_reset();
    fake_lisa_audio_reset();
}

bool tuner_test_shutdown_production(void)
{
    bool idle;
    fake_lisa_audio_snapshot_t audio;

    fake_lisa_audio_get_snapshot(&audio);
    (void)tunner_audio_play_stop();
    tuner_test_wake_worker();
    if (audio.playback_started &&
        !tuner_test_wait_for_audio_stops(audio.stop_calls + 1U, 250U)) {
        return false;
    }
    tunner_audio_play_deinit();
    idle = acmf_test_wait_until(fake_freertos_no_active_tasks, NULL, 250U);
    if (!idle) {
        return false;
    }
    (void)fake_freertos_reap_finished_tasks();
    (void)fake_freertos_release_abandoned_static_streams();
    return fake_freertos_no_live_tasks(NULL);
}

bool tuner_test_runtime_model_is_clean(void)
{
    fake_acomp_tuner_state_t state;

    fake_acomp_tuner_get_state(&state);
    return fake_runtime_is_clean() && state.registered_callbacks == 0U &&
           state.outstanding_tx_buffers == 0U &&
           state.checked_out_rx_buffers == 0U;
}

bool tuner_test_wait_for_acomp_calls(fake_acomp_tuner_operation_t operation,
                                     unsigned calls, uint32_t timeout_ms)
{
    acomp_wait_t wait = {.operation = operation, .calls = calls};

    return acmf_test_wait_until(acomp_calls_reached, &wait, timeout_ms);
}

bool tuner_test_wait_for_audio_writes(unsigned calls, uint32_t timeout_ms)
{
    audio_wait_t wait = {.calls = calls, .stop = false};

    return acmf_test_wait_until(audio_calls_reached, &wait, timeout_ms);
}

bool tuner_test_wait_for_audio_stops(unsigned calls, uint32_t timeout_ms)
{
    audio_wait_t wait = {.calls = calls, .stop = true};

    return acmf_test_wait_until(audio_calls_reached, &wait, timeout_ms);
}

void tuner_test_wake_worker(void)
{
    (void)fake_acomp_tuner_inject_event(TUNER_CB_EVENT_STREAM_UPDATE,
                                        NULL, 0U);
}
