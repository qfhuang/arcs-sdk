#ifndef BT_AUDIO_SEEK_FAKE_BT_STACK_CFG_H
#define BT_AUDIO_SEEK_FAKE_BT_STACK_CFG_H

#include <stddef.h>
#include <stdint.h>
#include "bt_audio_types.h"

size_t app_a2dp_get_media_peer_mtu(uint8_t conidx);
bt_audio_error_t bt_audio_framework_init(void);

#endif
