/* SPDX-License-Identifier: Apache-2.0 */

#ifndef WEBRTC_SESSION_H
#define WEBRTC_SESSION_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t video_tx_frames;
    uint32_t video_tx_drops;
    uint32_t video_tx_bytes;
    uint32_t video_rx_frames;
    uint32_t video_rx_bytes;
    uint32_t video_rx_invalid_jpeg;
    uint32_t video_rx_invalid_chunks;
    uint32_t video_rx_incomplete_frames;
    uint32_t audio_tx_packets;
    uint32_t audio_tx_drops;
    uint32_t session_restarts;
} webrtc_session_stats_t;

int webrtc_session_init(void);
int webrtc_session_start(void);
bool webrtc_session_is_streaming(void);
int webrtc_session_send_video(const uint8_t *jpeg, uint32_t size);
int webrtc_session_send_audio(const uint8_t *pcmu, size_t size);
void webrtc_session_get_stats(webrtc_session_stats_t *stats);

#endif /* WEBRTC_SESSION_H */
