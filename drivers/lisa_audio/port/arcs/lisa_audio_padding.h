/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdint.h>
#include <string.h>

#if defined(CONFIG_LISA_AUDIO_DIAGNOSTICS)
#define LISA_AUDIO_PADDING_BYTE 0x40
#define LISA_AUDIO_STARTUP_PADDING_BYTE 0x20
#else
#define LISA_AUDIO_PADDING_BYTE 0x00
#define LISA_AUDIO_STARTUP_PADDING_BYTE 0x00
#endif

static inline void lisa_audio_pad_buffer(void *buffer,
                                         uint32_t used_size,
                                         uint32_t total_size)
{
    if (used_size < total_size) {
        memset((uint8_t *)buffer + used_size,
               LISA_AUDIO_PADDING_BYTE,
               total_size - used_size);
    }
}

static inline void lisa_audio_pad_startup_buffer(void *buffer,
                                                 uint32_t total_size)
{
    memset(buffer, LISA_AUDIO_STARTUP_PADDING_BYTE, total_size);
}
