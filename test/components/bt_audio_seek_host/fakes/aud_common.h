#ifndef BT_AUDIO_SEEK_FAKE_AUD_COMMON_H
#define BT_AUDIO_SEEK_FAKE_AUD_COMMON_H

#include <stdint.h>

#define AUD_TYPE_SBC 1
#define AUD_TYPE_LC3 2
#define AUD_TYPE_MSBC 3
#define AUD_TYPE_CVSD 4

typedef struct {
    uint8_t conidx;
    uint8_t aud_type;
    uint8_t aud_ch;
    uint32_t aud_sample;
} aud_codec_info_t;

#endif
