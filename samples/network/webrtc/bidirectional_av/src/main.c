/*
 * Copyright (c) 2025, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "webrtc_av"
#include <lisa_log.h>

#include <stdint.h>
#include <string.h>

#include "FreeRTOS.h"
#include "audio.h"
#include "camera.h"
#include "network.h"
#include "task.h"
#include "webrtc_session.h"



static void video_task(void *arg)
{
    TickType_t wake_time = xTaskGetTickCount();
    const TickType_t frame_period = pdMS_TO_TICKS(1000U / CONFIG_WEBRTC_VIDEO_FPS);
    uint32_t encoded_frames = 0U;

    (void)arg;
    for (;;) {
        const uint8_t *jpeg;
        uint32_t jpeg_size;

        if (webrtc_camera_capture_jpeg(&jpeg, &jpeg_size) == 0) {
            encoded_frames++;
            if ((encoded_frames % 150U) == 0U) {
                LOGI("[DEBUG-jpeg-sw] encoded=%u size=%u",
                     encoded_frames, jpeg_size);
            }
            if (webrtc_session_is_streaming()) {
                (void)webrtc_session_send_video(jpeg, jpeg_size);
            }
        }
        vTaskDelayUntil(&wake_time, frame_period);
    }
}

static void audio_send_task(void *arg)
{
    uint8_t pcmu[WEBRTC_AUDIO_PACKET_BYTES];

    (void)arg;
    for (;;) {
        if (webrtc_audio_capture_pcmu(pcmu) == 0) {
            if (webrtc_session_is_streaming()) {
                (void)webrtc_session_send_audio(pcmu, sizeof(pcmu));
            }
        } else {
            vTaskDelay(pdMS_TO_TICKS(2U));
        }
    }
}

static void stats_task(void *arg)
{
    webrtc_session_stats_t previous = {0};

    (void)arg;
    for (;;) {
        webrtc_session_stats_t session;
        webrtc_audio_stats_t audio;
        uint32_t rx_frames;
        uint32_t rx_bytes;

        vTaskDelay(pdMS_TO_TICKS(5000U));
        webrtc_session_get_stats(&session);
        webrtc_audio_get_stats(&audio);
        rx_frames = session.video_rx_frames - previous.video_rx_frames;
        rx_bytes = session.video_rx_bytes - previous.video_rx_bytes;

        LOGI("video tx=%u drop=%u, rx=%u (%.2f fps, %.2f KiB/s), bad_jpeg=%u bad_chunk=%u incomplete=%u",
             session.video_tx_frames, session.video_tx_drops,
             session.video_rx_frames, (double)rx_frames / 5.0,
             (double)rx_bytes / (5.0 * 1024.0),
             session.video_rx_invalid_jpeg,
             session.video_rx_invalid_chunks,
             session.video_rx_incomplete_frames);
        LOGI("audio tx=%u drop=%u, rx=%u play=%u queue_drop=%u underrun=%u, restarts=%u",
             session.audio_tx_packets, session.audio_tx_drops,
             audio.received_packets, audio.played_packets,
             audio.receive_drops, audio.playback_underruns,
             session.session_restarts);
        previous = session;
    }
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    LOGI("Bidirectional WebRTC AV sample starting");
    LOGI("Video: QVGA MJPEG over binary DataChannel at %d fps", CONFIG_WEBRTC_VIDEO_FPS);
    LOGI("Audio: bidirectional PCMU, 8 kHz mono, 20 ms; AEC disabled");

    if (webrtc_network_init() != 0 ||
        webrtc_network_wait_ready(60000U) != 0 ||
        webrtc_network_sync_time() != 0) {
        LOGE("Network startup failed");
        return -1;
    }
    if (webrtc_camera_init() != 0 || webrtc_audio_init() != 0 ||
        webrtc_session_init() != 0 || webrtc_session_start() != 0) {
        LOGE("Media or WebRTC initialization failed");
        return -1;
    }

    if (xTaskCreate(video_task, "webrtc_video", 4096U, NULL,
                    tskIDLE_PRIORITY + 3U, NULL) != pdPASS ||
        xTaskCreate(audio_send_task, "webrtc_mic", 2048U, NULL,
                    tskIDLE_PRIORITY + 3U, NULL) != pdPASS ||
        xTaskCreate(stats_task, "webrtc_stats", 2048U, NULL,
                    tskIDLE_PRIORITY + 1U, NULL) != pdPASS) {
        LOGE("Cannot create media tasks");
        return -1;
    }


    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(10000U));
    }
}
