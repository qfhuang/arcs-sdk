/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "lisa_audio_diag_core.h"

#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)

typedef enum {
    LISA_AUDIO_DIAG_MARK_RECORD_START = 1,
    LISA_AUDIO_DIAG_MARK_RECORD_STOP,
    LISA_AUDIO_DIAG_MARK_PLAY_START,
    LISA_AUDIO_DIAG_MARK_PLAY_STOP,
    LISA_AUDIO_DIAG_MARK_RESET,
} lisa_audio_diag_marker_t;

void lisa_audio_diag_init(void);
lisa_audio_diag_token_t lisa_audio_diag_event_begin(lisa_audio_diag_stream_t stream,
                                                    uint64_t timestamp_us,
                                                    uint32_t event_bits,
                                                    uintptr_t expected_addr,
                                                    uint16_t samples,
                                                    uint8_t flags);
void lisa_audio_diag_event_complete(lisa_audio_diag_token_t token);
void lisa_audio_diag_transfer_result(lisa_audio_diag_token_t token,
                                     int32_t transfer_result,
                                     uintptr_t reported_addr,
                                     uint16_t samples,
                                     uint8_t flags);
void lisa_audio_diag_queue_result(lisa_audio_diag_token_t token,
                                  uint8_t queue_depth,
                                  int32_t submit_result,
                                  uint8_t flags);
void lisa_audio_diag_pairing(lisa_audio_diag_token_t record_token,
                             lisa_audio_diag_token_t echo_token);
void lisa_audio_diag_drop(lisa_audio_diag_token_t token, uint32_t drop_event);
lisa_audio_diag_token_t lisa_audio_diag_marker(lisa_audio_diag_stream_t stream,
                                               lisa_audio_diag_marker_t marker,
                                               uint64_t timestamp_us,
                                               uint32_t run_epoch);
bool lisa_audio_diag_trigger_event(lisa_audio_diag_trigger_reason_t reason,
                                   lisa_audio_diag_token_t token);
void lisa_audio_diag_status(void);
void lisa_audio_diag_dump(void);
void lisa_audio_diag_clear_trace(void);
void lisa_audio_diag_arm_trace(void);

#endif /* CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER */
