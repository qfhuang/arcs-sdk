#ifndef VINTF_HOST_AUD_COMMON_H
#define VINTF_HOST_AUD_COMMON_H

#include <stdint.h>

#define AUD_TYPE_SBC  0U
#define AUD_TYPE_MSBC 1U
#define AUD_TYPE_CVSD 2U
#define AUD_TYPE_LC3  3U

typedef struct {
    uint8_t conidx;
    uint8_t aud_type;
    uint8_t aud_ch;
    uint32_t aud_sample;
} aud_codec_info_t;

#endif
