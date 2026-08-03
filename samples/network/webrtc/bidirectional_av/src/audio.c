/*
 * Copyright (c) 2025, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "webrtc_audio"
#include <lisa_log.h>

#include "audio.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "FreeRTOS.h"
#include "lisa_audio.h"
#include "lisa_device.h"
#include "queue.h"
#include "task.h"

#define AUDIO_DEVICE_NAME "audio0"
#define AUDIO_CAPTURE_QUEUE_LENGTH 8U
#define AUDIO_PLAY_QUEUE_LENGTH 8U
#define AUDIO_START_PACKETS 3U

typedef struct {
    int16_t samples[WEBRTC_AUDIO_SAMPLES_PER_PACKET];
} pcm_frame_t;

typedef struct {
    uint8_t bytes[WEBRTC_AUDIO_PACKET_BYTES];
} pcmu_frame_t;

static lisa_device_t *audio_dev;
static QueueHandle_t capture_queue;
static QueueHandle_t play_queue;
static volatile uint32_t capture_drops;
static volatile uint32_t receive_drops;
static volatile uint32_t playback_underruns;
static volatile uint32_t received_packets;
static volatile uint32_t played_packets;

static uint8_t pcm16_to_ulaw(int16_t sample)
{
    int32_t value = sample;
    uint8_t sign = 0U;
    int exponent = 7;
    int mask;
    int mantissa;

    if (value < 0) {
        sign = 0x80U;
        value = -value;
    }
    if (value > 32635) {
        value = 32635;
    }
    value += 0x84;

    for (mask = 0x4000; exponent > 0 && (value & mask) == 0;
         mask >>= 1, --exponent) {
    }
    mantissa = (value >> (exponent + 3)) & 0x0f;
    return (uint8_t)~(sign | (uint8_t)(exponent << 4) | (uint8_t)mantissa);
}

static int16_t ulaw_to_pcm16(uint8_t value)
{
    int32_t magnitude;
    uint8_t encoded = (uint8_t)~value;

    magnitude = ((encoded & 0x0fU) << 3) + 0x84;
    magnitude <<= (encoded & 0x70U) >> 4;
    return (encoded & 0x80U) != 0U
               ? (int16_t)(0x84 - magnitude)
               : (int16_t)(magnitude - 0x84);
}

static void audio_record_callback(const lisa_audio_event_t *event, void *user_data)
{
    const int16_t *samples;
    uint32_t remaining;

    (void)user_data;
    if (event == NULL || event->record_buffer == NULL || capture_queue == NULL) {
        return;
    }

    samples = (const int16_t *)event->record_buffer;
    remaining = event->record_samples;
    while (remaining >= WEBRTC_AUDIO_SAMPLES_PER_PACKET) {
        if (xQueueSend(capture_queue, samples, 0) != pdTRUE) {
            pcm_frame_t discarded;
            (void)xQueueReceive(capture_queue, &discarded, 0);
            capture_drops++;
            (void)xQueueSend(capture_queue, samples, 0);
        }
        samples += WEBRTC_AUDIO_SAMPLES_PER_PACKET;
        remaining -= WEBRTC_AUDIO_SAMPLES_PER_PACKET;
    }
}

static void audio_playback_task(void *arg)
{
    TickType_t wake_time;
    pcmu_frame_t input;
    int16_t output[WEBRTC_AUDIO_SAMPLES_PER_PACKET];
    bool started = false;

    (void)arg;
    memset(output, 0, sizeof(output));
    wake_time = xTaskGetTickCount();

    for (;;) {
        if (!started &&
            uxQueueMessagesWaiting(play_queue) >= AUDIO_START_PACKETS) {
            started = true;
            LOGI("Downlink audio started with 60 ms buffer");
        }

        if (started && xQueueReceive(play_queue, &input, 0) == pdTRUE) {
            for (size_t i = 0; i < WEBRTC_AUDIO_SAMPLES_PER_PACKET; ++i) {
                output[i] = ulaw_to_pcm16(input.bytes[i]);
            }
            played_packets++;
        } else {
            memset(output, 0, sizeof(output));
            if (started) {
                playback_underruns++;
                started = false;
            }
        }

        if (lisa_audio_play_write(audio_dev, output,
                                  WEBRTC_AUDIO_SAMPLES_PER_PACKET) < 0) {
            LOGW("Audio playback write failed");
        }
        vTaskDelayUntil(&wake_time, pdMS_TO_TICKS(20));
    }
}

int webrtc_audio_init(void)
{
    lisa_audio_record_config_t record_config = {
        .format = {
            .sample_rate = LISA_AUDIO_RATE_8K,
            .channels = LISA_AUDIO_CH_LEFT,
            .sample_bits = LISA_AUDIO_BIT_16,
        },
        .gain = {.analog_gain = 8, .digital_gain = 0},
        .differential_input = true,
        .enable_hpf = true,
    };
    lisa_audio_play_config_t play_config = {
        .format = {
            .sample_rate = LISA_AUDIO_RATE_8K,
            .channels = LISA_AUDIO_CH_LEFT,
            .sample_bits = LISA_AUDIO_BIT_16,
        },
        .gain = {.analog_gain = 0, .digital_gain = 0},
        .buffer_count = 4U,
        .buffer_samples = WEBRTC_AUDIO_SAMPLES_PER_PACKET,
    };
    int ret;

    capture_queue = xQueueCreate(AUDIO_CAPTURE_QUEUE_LENGTH, sizeof(pcm_frame_t));
    play_queue = xQueueCreate(AUDIO_PLAY_QUEUE_LENGTH, sizeof(pcmu_frame_t));
    if (capture_queue == NULL || play_queue == NULL) {
        LOGE("Cannot create audio queues");
        return -1;
    }

    audio_dev = lisa_device_get(AUDIO_DEVICE_NAME);
    if (!lisa_device_ready(audio_dev)) {
        LOGE("Audio device is not ready");
        return -1;
    }

    ret = lisa_audio_register_callback(audio_dev, audio_record_callback, NULL);
    if (ret != LISA_DEVICE_OK) {
        LOGE("Audio callback registration failed: %d", ret);
        return ret;
    }
    ret = lisa_audio_record_config(audio_dev, &record_config);
    if (ret != LISA_DEVICE_OK) {
        LOGE("Audio record config failed: %d", ret);
        return ret;
    }
    ret = lisa_audio_play_config(audio_dev, &play_config);
    if (ret != LISA_DEVICE_OK) {
        LOGE("Audio play config failed: %d", ret);
        return ret;
    }
    ret = lisa_audio_play_start(audio_dev);
    if (ret != LISA_DEVICE_OK) {
        LOGE("Audio play start failed: %d", ret);
        return ret;
    }
    ret = lisa_audio_record_start(audio_dev);
    if (ret != LISA_DEVICE_OK) {
        LOGE("Audio record start failed: %d", ret);
        return ret;
    }

    if (xTaskCreate(audio_playback_task, "webrtc_play", 2048U, NULL,
                    tskIDLE_PRIORITY + 3U, NULL) != pdPASS) {
        LOGE("Cannot create playback task");
        return -1;
    }

    LOGI("Audio ready: PCMU 8 kHz mono, 20 ms, low playback gain, no AEC");
    return 0;
}

int webrtc_audio_capture_pcmu(uint8_t packet[WEBRTC_AUDIO_PACKET_BYTES])
{
    pcm_frame_t frame;

    if (packet == NULL || capture_queue == NULL ||
        xQueueReceive(capture_queue, &frame, 0) != pdTRUE) {
        return -1;
    }
    for (size_t i = 0; i < WEBRTC_AUDIO_SAMPLES_PER_PACKET; ++i) {
        packet[i] = pcm16_to_ulaw(frame.samples[i]);
    }
    return 0;
}

void webrtc_audio_receive_pcmu(const uint8_t *data, size_t size)
{
    pcmu_frame_t frame;

    if (data == NULL || play_queue == NULL) {
        return;
    }
    while (size >= sizeof(frame.bytes)) {
        memcpy(frame.bytes, data, sizeof(frame.bytes));
        if (xQueueSend(play_queue, &frame, 0) != pdTRUE) {
            pcmu_frame_t discarded;
            (void)xQueueReceive(play_queue, &discarded, 0);
            receive_drops++;
            (void)xQueueSend(play_queue, &frame, 0);
        }
        received_packets++;
        data += sizeof(frame.bytes);
        size -= sizeof(frame.bytes);
    }
}

void webrtc_audio_get_stats(webrtc_audio_stats_t *stats)
{
    if (stats == NULL) {
        return;
    }
    stats->capture_drops = capture_drops;
    stats->receive_drops = receive_drops;
    stats->playback_underruns = playback_underruns;
    stats->received_packets = received_packets;
    stats->played_packets = played_packets;
}
