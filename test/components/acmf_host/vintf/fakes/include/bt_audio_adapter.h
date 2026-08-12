#ifndef VINTF_HOST_BT_AUDIO_ADAPTER_H
#define VINTF_HOST_BT_AUDIO_ADAPTER_H

#include "aud_common.h"
#include <stddef.h>
#include <stdint.h>

typedef enum {
    BT_PROFILE_NONE = 0,
    BT_PROFILE_A2DP,
    BT_PROFILE_HFP,
    BT_PROFILE_LEA,
} bt_audio_profile_e;

typedef struct {
    void (*bt_event_start)(aud_codec_info_t codec_info);
    void (*bt_event_stop)(uint8_t conidx, uint8_t status);
    void (*bt_event_rcv_data)(const uint8_t *data, size_t size);
    void (*bt_event_pause)(void);
    void (*bt_event_resume)(aud_codec_info_t codec_info);
    void (*bt_audio_send_complete)(void);
    void (*bt_audio_send_buffer_release)(uint8_t conidx, uint8_t *data,
                                         uint16_t status);
} bt_audio_adapter_event_ops_t;

int bt_audio_adapter_registeer(bt_audio_adapter_event_ops_t *ops);
bt_audio_profile_e bt_audio_adapter_get_profile(void);
int bt_audio_adapter_start_audio_stream(bt_audio_profile_e profile);
int bt_audio_adapter_stop_audio_stream(bt_audio_profile_e profile);
int bt_audio_adapter_send_frames(uint8_t conidx, const uint8_t *data,
                                 size_t frame_count, size_t total_bytes);

#endif
