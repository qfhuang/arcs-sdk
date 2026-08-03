/* SPDX-License-Identifier: Apache-2.0 */

#ifndef WEBRTC_AUDIO_H
#define WEBRTC_AUDIO_H

#include <stddef.h>
#include <stdint.h>

#define WEBRTC_AUDIO_SAMPLES_PER_PACKET 160U
#define WEBRTC_AUDIO_PACKET_BYTES 160U

typedef struct {
    uint32_t capture_drops;
    uint32_t receive_drops;
    uint32_t playback_underruns;
    uint32_t received_packets;
    uint32_t played_packets;
} webrtc_audio_stats_t;

int webrtc_audio_init(void);
int webrtc_audio_capture_pcmu(uint8_t packet[WEBRTC_AUDIO_PACKET_BYTES]);
void webrtc_audio_receive_pcmu(const uint8_t *data, size_t size);
void webrtc_audio_get_stats(webrtc_audio_stats_t *stats);

#endif /* WEBRTC_AUDIO_H */
