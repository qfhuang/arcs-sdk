/*
 * Copyright (c) 2025, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "webrtc_peer"
#include <lisa_log.h>

#include "webrtc_session.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "FreeRTOS.h"
#include "audio.h"
#include "ca_certificate.h"
#include "network.h"
#include "peer.h"
#include "semphr.h"
#include "sysheap.h"
#include "task.h"
#include "video_chunk.h"

#define SIGNALING_URL_SIZE 256U
#define SESSION_TASK_STACK_SIZE 8192U
#define SESSION_BACKOFF_INITIAL_MS 1000U
#define SESSION_BACKOFF_MAX_MS 30000U
#define SESSION_SIGNALING_POLL_INTERVAL_MS 500U

static SemaphoreHandle_t peer_lock;
static PeerConnection *peer_connection;
static volatile PeerConnectionState peer_state = PEER_CONNECTION_CLOSED;
static volatile bool data_channel_open;
static video_chunk_reassembler_t video_reassembler;
static uint8_t *video_rx_buffer;
static uint32_t next_frame_id;
static webrtc_session_stats_t session_stats;

static void on_audio_track(uint8_t *data, size_t size, void *user_data)
{
    (void)user_data;
    webrtc_audio_receive_pcmu(data, size);
}

static void on_peer_state(PeerConnectionState state, void *user_data)
{
    (void)user_data;
    peer_state = state;
    if (state != PEER_CONNECTION_COMPLETED) {
        data_channel_open = false;
    }
    LOGI("PeerConnection state: %s", peer_connection_state_to_string(state));
}

static void on_data_channel_message(char *message, size_t size,
                                    void *user_data, uint16_t sid)
{
    const uint8_t *frame;
    size_t frame_size;
    int ret;

    (void)user_data;
    (void)sid;
    ret = video_chunk_reassembler_push(&video_reassembler,
                                       (const uint8_t *)message, size,
                                       &frame, &frame_size);
    if (ret != 1) {
        return;
    }

    if (!video_chunk_is_jpeg(frame, frame_size)) {
        session_stats.video_rx_invalid_jpeg++;
        return;
    }
    session_stats.video_rx_frames++;
    session_stats.video_rx_bytes += (uint32_t)frame_size;
}

static void on_data_channel_open(void *user_data)
{
    (void)user_data;
    data_channel_open = true;
    LOGI("Binary DataChannel opened");
}

static void on_data_channel_close(void *user_data)
{
    (void)user_data;
    data_channel_open = false;
    LOGW("DataChannel closed");
}

static int session_create(void)
{
    PeerConfiguration config = {
        .ice_servers = {
            {.urls = CONFIG_WEBRTC_STUN_URL},
            {
                .urls = CONFIG_WEBRTC_TURN_URL,
                .username = CONFIG_WEBRTC_TURN_USERNAME,
                .credential = CONFIG_WEBRTC_TURN_CREDENTIAL,
            },
        },
        .audio_codec = CODEC_PCMU,
        .video_codec = CODEC_NONE,
        .datachannel = DATA_CHANNEL_BINARY,
        .onaudiotrack = on_audio_track,
    };
    char signaling_url[SIGNALING_URL_SIZE];
    const char *room = CONFIG_WEBRTC_SIGNALING_ROOM;
    size_t room_len = strlen(room);
    int ret;

    if (room_len == 0U || room[0] == '/' || room[room_len - 1U] == '/' ||
        strchr(room, '+') != NULL || strchr(room, '#') != NULL) {
        LOGE("Signaling room must be a non-empty path without MQTT wildcards");
        return -1;
    }

    ret = snprintf(signaling_url, sizeof(signaling_url), "%s/%s",
                   CONFIG_WEBRTC_SIGNALING_BROKER, CONFIG_WEBRTC_SIGNALING_ROOM);
    if (ret < 0 || (size_t)ret >= sizeof(signaling_url)) {
        LOGE("Signaling URL is too long");
        return -1;
    }

    if (xSemaphoreTake(peer_lock, pdMS_TO_TICKS(1000U)) != pdTRUE) {
        return -1;
    }

    peer_connection = peer_connection_create(&config);
    if (peer_connection == NULL) {
        xSemaphoreGive(peer_lock);
        LOGE("PeerConnection allocation failed");
        return -1;
    }
    peer_connection_oniceconnectionstatechange(peer_connection, on_peer_state);
    peer_connection_ondatachannel(peer_connection, on_data_channel_message,
                                  on_data_channel_open, on_data_channel_close);

    ret = peer_signaling_set_ca_cert(webrtc_signaling_ca_certificate);
    if (ret == 0) {
        ret = peer_signaling_connect(signaling_url,
                                     CONFIG_WEBRTC_SIGNALING_TOKEN,
                                     peer_connection);
    }
    if (ret != 0) {
        peer_connection_destroy(peer_connection);
        peer_connection = NULL;
        peer_state = PEER_CONNECTION_CLOSED;
        xSemaphoreGive(peer_lock);
        LOGE("Secure signaling setup failed: %d", ret);
        return ret;
    }

    peer_state = PEER_CONNECTION_NEW;
    data_channel_open = false;
    video_chunk_reassembler_reset(&video_reassembler);
    xSemaphoreGive(peer_lock);
    LOGI("Signaling connected: broker=%s room=%s",
         CONFIG_WEBRTC_SIGNALING_BROKER, CONFIG_WEBRTC_SIGNALING_ROOM);
    return 0;
}

static void session_destroy(void)
{
    xSemaphoreTake(peer_lock, portMAX_DELAY);
    data_channel_open = false;
    if (peer_connection != NULL) {
        peer_signaling_disconnect();
        peer_connection_destroy(peer_connection);
        peer_connection = NULL;
    }
    peer_state = PEER_CONNECTION_CLOSED;
    video_chunk_reassembler_reset(&video_reassembler);
    xSemaphoreGive(peer_lock);
}

static bool session_failed(void)
{
    return peer_state == PEER_CONNECTION_FAILED ||
           peer_state == PEER_CONNECTION_DISCONNECTED ||
           peer_state == PEER_CONNECTION_CLOSED;
}

static void session_task(void *arg)
{
    uint32_t backoff_ms = SESSION_BACKOFF_INITIAL_MS;
    bool was_connected = false;
    TickType_t last_signaling_poll = 0;

    (void)arg;
    for (;;) {
        if (webrtc_network_wait_ready(0U) != 0) {
            continue;
        }
        if (webrtc_network_sync_time() != 0 || session_create() != 0) {
            vTaskDelay(pdMS_TO_TICKS(backoff_ms));
            backoff_ms = backoff_ms < SESSION_BACKOFF_MAX_MS / 2U
                             ? backoff_ms * 2U
                             : SESSION_BACKOFF_MAX_MS;
            continue;
        }

        for (;;) {
            TickType_t now;
            int signaling_ret = 0;
            int peer_ret;

            if (!webrtc_network_is_ready()) {
                LOGW("Network lost; rebuilding WebRTC session");
                break;
            }
            if (xSemaphoreTake(peer_lock, pdMS_TO_TICKS(100U)) != pdTRUE) {
                vTaskDelay(pdMS_TO_TICKS(1U));
                continue;
            }
            /* Signaling polls block up to CONFIG_LIBPEER_TLS_READ_TIMEOUT
             * while holding peer_lock. During connection setup poll every
             * iteration for low SDP latency; once media flows, throttle so
             * the media loop keeps draining ICE consent and SCTP packets. */
            now = xTaskGetTickCount();
            if (peer_state != PEER_CONNECTION_COMPLETED ||
                (now - last_signaling_poll) >=
                    pdMS_TO_TICKS(SESSION_SIGNALING_POLL_INTERVAL_MS)) {
                signaling_ret = peer_signaling_loop();
                last_signaling_poll = now;
            }
            peer_ret = peer_connection != NULL
                           ? peer_connection_loop(peer_connection)
                           : -1;
            xSemaphoreGive(peer_lock);

            if (peer_state == PEER_CONNECTION_COMPLETED) {
                was_connected = true;
                backoff_ms = SESSION_BACKOFF_INITIAL_MS;
            }
            if (signaling_ret != 0 || peer_ret < 0 || session_failed()) {
                LOGW("Session loop stopped: signaling=%d peer=%d state=%d",
                     signaling_ret, peer_ret, peer_state);
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(1U));
        }

        session_destroy();
        session_stats.session_restarts++;
        vTaskDelay(pdMS_TO_TICKS(was_connected ? SESSION_BACKOFF_INITIAL_MS
                                               : backoff_ms));
        if (!was_connected && backoff_ms < SESSION_BACKOFF_MAX_MS) {
            backoff_ms = backoff_ms < SESSION_BACKOFF_MAX_MS / 2U
                             ? backoff_ms * 2U
                             : SESSION_BACKOFF_MAX_MS;
        }
        was_connected = false;
    }
}

int webrtc_session_init(void)
{
    peer_lock = xSemaphoreCreateMutex();
    video_rx_buffer = (uint8_t *)exram_malloc(32U,
                                              CONFIG_WEBRTC_VIDEO_MAX_FRAME_SIZE);
    if (peer_lock == NULL || video_rx_buffer == NULL) {
        LOGE("Cannot allocate WebRTC session resources");
        return -1;
    }
    video_chunk_reassembler_init(&video_reassembler, video_rx_buffer,
                                 CONFIG_WEBRTC_VIDEO_MAX_FRAME_SIZE);
    if (peer_init() != 0) {
        LOGE("libpeer initialization failed");
        return -1;
    }
    return 0;
}

int webrtc_session_start(void)
{
    return xTaskCreate(session_task, "webrtc_peer", SESSION_TASK_STACK_SIZE,
                       NULL, tskIDLE_PRIORITY + 4U, NULL) == pdPASS
               ? 0
               : -1;
}

bool webrtc_session_is_streaming(void)
{
    return peer_state == PEER_CONNECTION_COMPLETED && data_channel_open;
}

int webrtc_session_send_video(const uint8_t *jpeg, uint32_t size)
{
    uint8_t message[VIDEO_CHUNK_HEADER_SIZE + VIDEO_CHUNK_PAYLOAD_SIZE];
    uint32_t frame_id;
    uint32_t offset = 0U;

    if (jpeg == NULL || size == 0U || size > CONFIG_WEBRTC_VIDEO_MAX_FRAME_SIZE ||
        !video_chunk_is_jpeg(jpeg, size)) {
        session_stats.video_tx_drops++;
        return -1;
    }

    frame_id = ++next_frame_id;
    while (offset < size) {
        uint32_t remaining = size - offset;
        uint16_t payload_size = remaining > VIDEO_CHUNK_PAYLOAD_SIZE
                                    ? VIDEO_CHUNK_PAYLOAD_SIZE
                                    : (uint16_t)remaining;
        uint8_t flags = 0U;
        size_t message_size;
        int ret;

        if (offset == 0U) {
            flags |= VIDEO_CHUNK_FLAG_START;
        }
        if (offset + payload_size == size) {
            flags |= VIDEO_CHUNK_FLAG_END;
        }
        message_size = video_chunk_encode(message, sizeof(message), flags,
                                          frame_id, size, offset,
                                          jpeg + offset, payload_size);
        /* 信令轮询会持有 peer_lock 最长 CONFIG_LIBPEER_TLS_READ_TIMEOUT(100ms)，
         * 视频分片等待需大于该值，否则每次轮询都会整帧作废 */
        if (message_size == 0U ||
            xSemaphoreTake(peer_lock, pdMS_TO_TICKS(120U)) != pdTRUE) {
            session_stats.video_tx_drops++;
            return -1;
        }
        if (peer_connection == NULL || !webrtc_session_is_streaming()) {
            xSemaphoreGive(peer_lock);
            session_stats.video_tx_drops++;
            return -1;
        }
        ret = peer_connection_datachannel_send(peer_connection,
                                               (char *)message, message_size);
        xSemaphoreGive(peer_lock);
        if (ret < 0) {
            session_stats.video_tx_drops++;
            return ret;
        }
        offset += payload_size;
        taskYIELD();
    }

    session_stats.video_tx_frames++;
    session_stats.video_tx_bytes += size;
    return 0;
}

int webrtc_session_send_audio(const uint8_t *pcmu, size_t size)
{
    int ret;

    if (pcmu == NULL || size != WEBRTC_AUDIO_PACKET_BYTES ||
        xSemaphoreTake(peer_lock, pdMS_TO_TICKS(2U)) != pdTRUE) {
        session_stats.audio_tx_drops++;
        return -1;
    }
    if (peer_connection == NULL || peer_state != PEER_CONNECTION_COMPLETED) {
        xSemaphoreGive(peer_lock);
        session_stats.audio_tx_drops++;
        return -1;
    }
    ret = peer_connection_send_audio(peer_connection, pcmu, size);
    xSemaphoreGive(peer_lock);
    if (ret < 0) {
        session_stats.audio_tx_drops++;
    } else {
        session_stats.audio_tx_packets++;
    }
    return ret;
}

void webrtc_session_get_stats(webrtc_session_stats_t *stats)
{
    if (stats == NULL) {
        return;
    }
    *stats = session_stats;
    stats->video_rx_invalid_chunks = video_reassembler.invalid_chunks;
    stats->video_rx_incomplete_frames = video_reassembler.incomplete_frames;
}
