/*
 * Copyright (c) 2026 Anhui Listenai Co., Ltd.
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file main.c
 * @brief 按键触发的 Thinker 音频录制、降噪和对比播放示例
 */

#define LOG_TAG "audio_denoise"

#include <lisa_log.h>

#include <IOMuxManager.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <sysutils.h>

#include "FreeRTOS.h"
#include "task.h"
#include "denoise_model.h"
#include "dsp/rnnoise.h"
#include "lisa_adc.h"
#include "lisa_audio.h"
#include "lisa_device.h"
#include "sysheap.h"

#define AUDIO_DEVICE_NAME "audio0"
#define ADC_DEVICE_NAME   "adc0"

#define KEY_ADC_CHANNEL      (4U)
#define KEY_ADC_PIN          (6U)
#define KEY_REFERENCE_MV     (3600U)
#define KEY_RESOLUTION_BITS  (10U)
#define KEY_PRESSED_MAX_MV   (600U)
#define KEY_POLL_INTERVAL_MS (20U)
#define KEY_DEBOUNCE_SAMPLES (3U)

#define AUDIO_SAMPLE_RATE_HZ    (48000U)
#define AUDIO_SAMPLE_RATE       LISA_AUDIO_RATE_48K
#define AUDIO_SAMPLE_BITS       LISA_AUDIO_BIT_16
#define AUDIO_CHANNELS          LISA_AUDIO_CH_LEFT
#define AUDIO_RECORD_SECONDS    (3U)
#define AUDIO_RECORD_TIMEOUT_MS (AUDIO_RECORD_SECONDS * 1000U + 500U)
#define AUDIO_RECORD_POLL_MS    (10U)
#define AUDIO_TOTAL_SAMPLES     (AUDIO_SAMPLE_RATE_HZ * AUDIO_RECORD_SECONDS)
#define AUDIO_TOTAL_BYTES       (AUDIO_TOTAL_SAMPLES * sizeof(int16_t))
#define AUDIO_FRAME_SAMPLES     (480U)
#define AUDIO_PLAY_BUFFERS      (12U)
#define AUDIO_PLAY_SAMPLES      (480U)
#define AUDIO_RECORD_GAIN       (16)
#define AUDIO_RECORD_DIGITAL    (8)
#define AUDIO_PLAY_GAIN         (0)
#define AUDIO_PLAY_DIGITAL      (-12)
#define AUDIO_GAP_MS            (500U)

#define DENOISE_TASK_STACK_WORDS (16384U)

static lisa_device_t *s_audio_device;
static lisa_device_t *s_adc_device;
static int16_t *s_record_buffer;
static int16_t *s_denoised_buffer;
static volatile uint32_t s_recorded_samples;
static volatile bool s_recording;

static StackType_t s_denoise_task_stack[DENOISE_TASK_STACK_WORDS] __psram_noinit__ __attribute__((aligned(16)));
static StaticTask_t s_denoise_task_tcb;

/* PB06 is adc_ch4 with aon_fun_index 3 in soc/arcs/pinmux.yaml. */
void lisa_adc_pinmux(void)
{
    AON_IOMuxManager_PinConfigure(CSK_IOMUX_PAD_B, KEY_ADC_PIN, CSK_AON_IOMUX_FUNC_ALTER3);
}

static void audio_event_callback(const lisa_audio_event_t *event, void *user_data)
{
    (void)user_data;

    if (event == NULL || event->record_buffer == NULL || !s_recording) {
        return;
    }

    uint32_t recorded = s_recorded_samples;
    if (recorded >= AUDIO_TOTAL_SAMPLES) {
        return;
    }

    uint32_t remaining = AUDIO_TOTAL_SAMPLES - recorded;
    uint32_t samples = event->record_samples < remaining ? event->record_samples : remaining;
    memcpy(&s_record_buffer[recorded], event->record_buffer, samples * sizeof(int16_t));
    s_recorded_samples = recorded + samples;
}

static int key_read(bool *pressed, uint32_t *voltage_mv)
{
    uint16_t raw_value = 0U;
    int ret = lisa_adc_read(s_adc_device, KEY_ADC_CHANNEL, &raw_value);

    if (ret != LISA_DEVICE_OK) {
        return ret;
    }

    uint32_t voltage = LISA_ADC_RAW_TO_MV(raw_value, KEY_REFERENCE_MV, KEY_RESOLUTION_BITS);
    if (pressed != NULL) {
        *pressed = voltage <= KEY_PRESSED_MAX_MV;
    }
    if (voltage_mv != NULL) {
        *voltage_mv = voltage;
    }
    return LISA_DEVICE_OK;
}

static void wait_for_key_state(bool expected_pressed)
{
    uint32_t stable_samples = 0U;

    while (stable_samples < KEY_DEBOUNCE_SAMPLES) {
        bool pressed = false;
        if (key_read(&pressed, NULL) == LISA_DEVICE_OK && pressed == expected_pressed) {
            stable_samples++;
        } else {
            stable_samples = 0U;
        }
        vTaskDelay(pdMS_TO_TICKS(KEY_POLL_INTERVAL_MS));
    }
}

static int record_audio(void)
{
    lisa_audio_record_config_t record_config = {
        .format =
            {
                .sample_rate = AUDIO_SAMPLE_RATE,
                .channels = AUDIO_CHANNELS,
                .sample_bits = AUDIO_SAMPLE_BITS,
            },
        .gain =
            {
                .analog_gain = AUDIO_RECORD_GAIN,
                .digital_gain = AUDIO_RECORD_DIGITAL,
            },
        .differential_input = true,
        .enable_hpf = true,
    };

    int ret = lisa_audio_record_config(s_audio_device, &record_config);
    if (ret != LISA_DEVICE_OK) {
        LOGE("record config failed: %d", ret);
        return ret;
    }

    s_recorded_samples = 0U;
    s_recording = true;
    LOGI("step 1/4: recording %u seconds at %u Hz", AUDIO_RECORD_SECONDS, AUDIO_SAMPLE_RATE_HZ);

    ret = lisa_audio_record_start(s_audio_device);
    if (ret != LISA_DEVICE_OK) {
        s_recording = false;
        LOGE("record start failed: %d", ret);
        return ret;
    }

    TickType_t record_started = xTaskGetTickCount();
    while (s_recorded_samples < AUDIO_TOTAL_SAMPLES &&
           xTaskGetTickCount() - record_started < pdMS_TO_TICKS(AUDIO_RECORD_TIMEOUT_MS)) {
        vTaskDelay(pdMS_TO_TICKS(AUDIO_RECORD_POLL_MS));
    }
    ret = lisa_audio_record_stop(s_audio_device);
    s_recording = false;
    if (ret != LISA_DEVICE_OK) {
        LOGE("record stop failed: %d", ret);
        return ret;
    }

    if (s_recorded_samples < AUDIO_TOTAL_SAMPLES) {
        LOGW("recording timed out: samples=%u expected=%u", s_recorded_samples, AUDIO_TOTAL_SAMPLES);
    } else {
        LOGI("recording complete: samples=%u", s_recorded_samples);
    }
    vTaskDelay(pdMS_TO_TICKS(20U));
    return s_recorded_samples == 0U ? LISA_DEVICE_ERR_IO : LISA_DEVICE_OK;
}

static int16_t float_to_pcm16(float sample)
{
    if (!isfinite(sample)) {
        return 0;
    }
    if (sample >= 32767.0f) {
        return INT16_MAX;
    }
    if (sample <= -32768.0f) {
        return INT16_MIN;
    }
    return (int16_t)lrintf(sample);
}

static int denoise_audio(uint32_t sample_count)
{
    float input_frame[AUDIO_FRAME_SAMPLES];
    float output_frame[AUDIO_FRAME_SAMPLES];
    DenoiseState *state = rnnoise_create(NULL);

    if (state == NULL) {
        LOGE("create DSP state failed");
        return -1;
    }

    uint32_t frame_count = sample_count / AUDIO_FRAME_SAMPLES;
    LOGI("step 2/4: denoising %u frames", frame_count);
    denoise_model_reset_error();

    for (uint32_t frame = 0U; frame < frame_count; frame++) {
        uint32_t offset = frame * AUDIO_FRAME_SAMPLES;
        for (uint32_t index = 0U; index < AUDIO_FRAME_SAMPLES; index++) {
            input_frame[index] = (float)s_record_buffer[offset + index];
        }

        (void)rnnoise_process_frame(state, output_frame, input_frame);
        if (denoise_model_last_error() != 0) {
            LOGE("Thinker inference failed at frame %u", frame);
            rnnoise_destroy(state);
            return -1;
        }

        for (uint32_t index = 0U; index < AUDIO_FRAME_SAMPLES; index++) {
            s_denoised_buffer[offset + index] = float_to_pcm16(output_frame[index]);
        }

        if ((frame + 1U) % 100U == 0U || frame + 1U == frame_count) {
            LOGI("denoise progress: %u/%u frames", frame + 1U, frame_count);
        }
    }

    rnnoise_destroy(state);
    LOGI("denoising complete");
    return 0;
}

static int play_audio(const int16_t *buffer, uint32_t sample_count, const char *description)
{
    lisa_audio_play_config_t play_config = {
        .format =
            {
                .sample_rate = AUDIO_SAMPLE_RATE,
                .channels = AUDIO_CHANNELS,
                .sample_bits = AUDIO_SAMPLE_BITS,
            },
        .gain =
            {
                .analog_gain = AUDIO_PLAY_GAIN,
                .digital_gain = AUDIO_PLAY_DIGITAL,
            },
        .buffer_count = AUDIO_PLAY_BUFFERS,
        .buffer_samples = AUDIO_PLAY_SAMPLES,
    };

    int ret = lisa_audio_play_config(s_audio_device, &play_config);
    if (ret != LISA_DEVICE_OK) {
        LOGE("%s play config failed: %d", description, ret);
        return ret;
    }

    LOGI("playing %s: samples=%u", description, sample_count);
    ret = lisa_audio_play_start(s_audio_device);
    if (ret != LISA_DEVICE_OK) {
        LOGE("%s play start failed: %d", description, ret);
        return ret;
    }

    int written = lisa_audio_play_write(s_audio_device, buffer, sample_count);
    if (written != (int)sample_count) {
        LOGE("%s play write failed: written=%d expected=%u", description, written, sample_count);
        (void)lisa_audio_play_stop(s_audio_device);
        return written < 0 ? written : LISA_DEVICE_ERR_IO;
    }

    ret = lisa_audio_play_flush(s_audio_device);
    if (ret == LISA_DEVICE_OK) {
        ret = lisa_audio_play_stop(s_audio_device);
    } else {
        (void)lisa_audio_play_stop(s_audio_device);
    }
    if (ret != LISA_DEVICE_OK) {
        LOGE("%s play finish failed: %d", description, ret);
        return ret;
    }

    LOGI("%s playback complete", description);
    return LISA_DEVICE_OK;
}

static int run_audio_comparison(void)
{
    int ret = record_audio();
    if (ret != LISA_DEVICE_OK) {
        return ret;
    }

    uint32_t recorded_samples = s_recorded_samples;
    uint32_t usable_samples = recorded_samples - recorded_samples % AUDIO_FRAME_SAMPLES;
    if (usable_samples == 0U) {
        LOGE("recording is shorter than one %u-sample frame", AUDIO_FRAME_SAMPLES);
        return -1;
    }
    if (usable_samples != recorded_samples) {
        LOGW("trim trailing samples for DSP: recorded=%u usable=%u", recorded_samples, usable_samples);
    }

    if (denoise_audio(usable_samples) != 0) {
        return -1;
    }

    LOGI("step 3/4: original audio");
    ret = play_audio(s_record_buffer, usable_samples, "original audio");
    if (ret != LISA_DEVICE_OK) {
        return ret;
    }

    vTaskDelay(pdMS_TO_TICKS(AUDIO_GAP_MS));
    LOGI("step 4/4: denoised audio");
    ret = play_audio(s_denoised_buffer, usable_samples, "denoised audio");
    if (ret == LISA_DEVICE_OK) {
        LOGI("comparison complete; press KEY1 to run again");
    }
    return ret;
}

static int devices_init(void)
{
    s_audio_device = lisa_device_get(AUDIO_DEVICE_NAME);
    if (!lisa_device_ready(s_audio_device)) {
        LOGE("%s device not ready", AUDIO_DEVICE_NAME);
        return -1;
    }

    s_adc_device = lisa_device_get(ADC_DEVICE_NAME);
    if (!lisa_device_ready(s_adc_device)) {
        LOGE("%s device not ready", ADC_DEVICE_NAME);
        return -1;
    }

    lisa_adc_channel_config_t key_config = {
        .reference = LISA_ADC_REF_VDD_3V6,
        .resolution = LISA_ADC_RESOLUTION_10BIT,
    };
    int ret = lisa_adc_channel_setup(s_adc_device, KEY_ADC_CHANNEL, &key_config);
    if (ret != LISA_DEVICE_OK) {
        LOGE("configure KEY1 ADC channel failed: %d", ret);
        return ret;
    }

    ret = lisa_audio_register_callback(s_audio_device, audio_event_callback, NULL);
    if (ret != LISA_DEVICE_OK) {
        LOGE("register audio callback failed: %d", ret);
        return ret;
    }

    return LISA_DEVICE_OK;
}

static void audio_denoise_task(void *argument)
{
    (void)argument;

    LOGI("Thinker audio denoise comparison sample");
    LOGI("chain: KEY1 -> record -> denoise -> original playback -> denoised playback");

    if (devices_init() != LISA_DEVICE_OK) {
        goto stop;
    }

    s_record_buffer = (int16_t *)exram_malloc(32U, AUDIO_TOTAL_BYTES);
    s_denoised_buffer = (int16_t *)exram_malloc(32U, AUDIO_TOTAL_BYTES);
    if (s_record_buffer == NULL || s_denoised_buffer == NULL) {
        LOGE("allocate audio buffers failed: each=%u bytes", (uint32_t)AUDIO_TOTAL_BYTES);
        goto cleanup_buffers;
    }

    if (denoise_model_init() != 0) {
        LOGE("denoise model init failed");
        goto cleanup_buffers;
    }

    wait_for_key_state(false);
    LOGI("ready; press KEY1 (PB06) to record %u seconds", AUDIO_RECORD_SECONDS);

    while (true) {
        uint32_t key_voltage_mv = 0U;
        wait_for_key_state(true);
        if (key_read(NULL, &key_voltage_mv) == LISA_DEVICE_OK) {
            LOGI("KEY1 pressed: %u mV", key_voltage_mv);
        } else {
            LOGI("KEY1 pressed");
        }

        if (run_audio_comparison() != LISA_DEVICE_OK) {
            LOGE("audio comparison failed; release and press KEY1 to retry");
        }
        wait_for_key_state(false);
    }

    (void)denoise_model_deinit();
cleanup_buffers:
    if (s_denoised_buffer != NULL) {
        exram_free(s_denoised_buffer);
        s_denoised_buffer = NULL;
    }
    if (s_record_buffer != NULL) {
        exram_free(s_record_buffer);
        s_record_buffer = NULL;
    }
cleanup_callback:
    (void)lisa_audio_unregister_callback(s_audio_device, audio_event_callback);
stop:
    vTaskDelete(NULL);
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    TaskHandle_t task = xTaskCreateStatic(audio_denoise_task, "audio_denoise", DENOISE_TASK_STACK_WORDS, NULL,
                                          CONFIG_MAIN_TASK_PRIORITY, s_denoise_task_stack, &s_denoise_task_tcb);
    if (task == NULL) {
        LOGE("create audio denoise task failed");
        return -1;
    }

    return 0;
}
