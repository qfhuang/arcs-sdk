#include "fake_vintf_dependencies.h"

#include "bt_audio_adapter.h"
#include "bt_audio_framework.h"
#include "bt_audio_session.h"
#include "lisa_device.h"
#include "lisa_hwtimer.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

static unsigned int s_start_calls;
static unsigned int s_stop_calls;
static bt_audio_profile_e s_profile = BT_PROFILE_A2DP;
static uintptr_t s_next_session = 1U;

void fake_vintf_dependencies_reset(void)
{
    s_start_calls = 0U;
    s_stop_calls = 0U;
    s_profile = BT_PROFILE_A2DP;
    s_next_session = 1U;
}

unsigned int fake_vintf_start_calls(void)
{
    return s_start_calls;
}

unsigned int fake_vintf_stop_calls(void)
{
    return s_stop_calls;
}

int bt_audio_adapter_registeer(bt_audio_adapter_event_ops_t *ops)
{
    return ops == NULL ? -1 : 0;
}

bt_audio_profile_e bt_audio_adapter_get_profile(void)
{
    return s_profile;
}

int bt_audio_adapter_start_audio_stream(bt_audio_profile_e profile)
{
    s_profile = profile;
    s_start_calls++;
    return 0;
}

int bt_audio_adapter_stop_audio_stream(bt_audio_profile_e profile)
{
    (void)profile;
    s_stop_calls++;
    return 0;
}

int bt_audio_adapter_send_frames(uint8_t conidx, const uint8_t *data,
                                 size_t frame_count, size_t total_bytes)
{
    (void)conidx;
    (void)data;
    (void)frame_count;
    (void)total_bytes;
    return 0;
}

bt_audio_error_t bt_audio_framework_init(void)
{
    return BT_AUDIO_OK;
}

bt_audio_error_t bt_audio_session_create(const bt_audio_session_config_t *config,
                                         bt_audio_session_handle_t *session)
{
    if (config == NULL || session == NULL) {
        return BT_AUDIO_ERR_INVALID_PARAM;
    }
    *session = (void *)s_next_session++;
    return BT_AUDIO_OK;
}

bt_audio_error_t bt_audio_session_start(bt_audio_session_handle_t session,
                                        const bt_audio_codec_config_t *config)
{
    return session != NULL && config != NULL ? BT_AUDIO_OK :
                                               BT_AUDIO_ERR_INVALID_PARAM;
}

bt_audio_error_t bt_audio_session_stop(bt_audio_session_handle_t session)
{
    return session != NULL ? BT_AUDIO_OK : BT_AUDIO_ERR_INVALID_PARAM;
}

bt_audio_error_t bt_audio_session_destroy(bt_audio_session_handle_t session)
{
    return session != NULL ? BT_AUDIO_OK : BT_AUDIO_ERR_INVALID_PARAM;
}

bt_audio_error_t bt_audio_session_get_codec_params(
    bt_audio_session_handle_t session, uint32_t *frame_duration_us,
    size_t *frame_size_bytes)
{
    if (session == NULL || frame_duration_us == NULL ||
        frame_size_bytes == NULL) {
        return BT_AUDIO_ERR_INVALID_PARAM;
    }
    *frame_duration_us = 10000U;
    *frame_size_bytes = 128U;
    return BT_AUDIO_OK;
}

uint16_t app_a2dp_get_media_peer_mtu(uint8_t conidx)
{
    (void)conidx;
    return 512U;
}

lisa_device_t *lisa_device_get(const char *name)
{
    (void)name;
    return NULL;
}

int lisa_hwtimer_set_callback(lisa_device_t *dev, uint8_t channel,
                              lisa_hwtimer_callback_t callback,
                              void *user_data)
{
    (void)dev;
    (void)channel;
    (void)callback;
    (void)user_data;
    return 0;
}

int lisa_hwtimer_set_frequency(lisa_device_t *dev, uint8_t channel,
                               uint32_t frequency)
{
    (void)dev;
    (void)channel;
    (void)frequency;
    return 0;
}

int lisa_hwtimer_start(lisa_device_t *dev, uint8_t channel, uint32_t count,
                       lisa_hwtimer_mode_t mode)
{
    (void)dev;
    (void)channel;
    (void)count;
    (void)mode;
    return 0;
}

int lisa_hwtimer_stop(lisa_device_t *dev, uint8_t channel)
{
    (void)dev;
    (void)channel;
    return 0;
}

void app_avrcp_set_absolute_volume(uint8_t conidx, uint8_t volume)
{
    (void)conidx;
    (void)volume;
}
