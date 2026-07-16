/*
 * Copyright (c) 2025, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file main.c
 * @brief Camera to UVC streaming demo
 *
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "FreeRTOS.h"
#include "task.h"

#include "camera/video_camera.h"
#include "uvc/uvc_stream.h"
#include "sysheap.h"

#if (defined(CONFIG_UVC_JPEG_OUTPUT_ENCODE) && CONFIG_UVC_JPEG_OUTPUT_ENCODE) || \
    (defined(CONFIG_UVC_JPEG_OUTPUT_DECODE) && CONFIG_UVC_JPEG_OUTPUT_DECODE) || \
    (defined(CONFIG_UVC_JPEG_OUTPUT_DECODE_SCALE) && CONFIG_UVC_JPEG_OUTPUT_DECODE_SCALE)
#include "lisa_jpeg.h"
#endif

#define TAG "main"
#include <lisa_log.h>

#ifndef CONFIG_UVC_OUTPUT_WIDTH
#define CONFIG_UVC_OUTPUT_WIDTH CONFIG_IMAGE_WIDTH
#endif

#ifndef CONFIG_UVC_OUTPUT_HEIGHT
#define CONFIG_UVC_OUTPUT_HEIGHT CONFIG_IMAGE_HEIGHT
#endif

#ifndef CONFIG_UVC_JPEG_OUTPUT_DIRECT
#define CONFIG_UVC_JPEG_OUTPUT_DIRECT 0
#endif

#ifndef CONFIG_UVC_JPEG_OUTPUT_ENCODE
#define CONFIG_UVC_JPEG_OUTPUT_ENCODE 0
#endif

#ifndef CONFIG_UVC_JPEG_OUTPUT_DECODE
#define CONFIG_UVC_JPEG_OUTPUT_DECODE 0
#endif

#ifndef CONFIG_UVC_JPEG_OUTPUT_DECODE_SCALE
#define CONFIG_UVC_JPEG_OUTPUT_DECODE_SCALE 0
#endif

#if !CONFIG_UVC_JPEG_OUTPUT_DIRECT && !CONFIG_UVC_JPEG_OUTPUT_ENCODE && \
    !CONFIG_UVC_JPEG_OUTPUT_DECODE && !CONFIG_UVC_JPEG_OUTPUT_DECODE_SCALE
#error "Select one UVC output mode: DIRECT, ENCODE, DECODE, or DECODE_SCALE"
#endif

#ifndef CONFIG_UVC_JPEG_CAPTURE_INTERVAL_MS
#define CONFIG_UVC_JPEG_CAPTURE_INTERVAL_MS 0
#endif

#ifndef CONFIG_UVC_JPEG_CAMERA_WARMUP_FRAME_COUNT
#define CONFIG_UVC_JPEG_CAMERA_WARMUP_FRAME_COUNT 4
#endif

#ifndef CONFIG_UVC_JPEG_ENCODE_QUALITY
#define CONFIG_UVC_JPEG_ENCODE_QUALITY 50
#endif

#ifndef CONFIG_UVC_JPEG_DECODE_SCALE_DENOM
#define CONFIG_UVC_JPEG_DECODE_SCALE_DENOM 4
#endif

#ifndef CONFIG_UVC_JPEG_DECODE_DMA2D_STRIP_MCU_ROWS
#define CONFIG_UVC_JPEG_DECODE_DMA2D_STRIP_MCU_ROWS 1
#endif

#ifndef CONFIG_UVC_JPEG_DECODE_SCALE_FULL_FRAME
#define CONFIG_UVC_JPEG_DECODE_SCALE_FULL_FRAME 0
#endif

#define UVC_SAMPLE_CAMERA_FORMAT     LISA_CAMERA_PIXFMT_YUV422
#define UVC_SAMPLE_RAW_UVC_FORMAT    LISA_CAMERA_PIXFMT_YUV422
#define UVC_SAMPLE_CAMERA_WIDTH      CONFIG_IMAGE_WIDTH
#define UVC_SAMPLE_CAMERA_HEIGHT     CONFIG_IMAGE_HEIGHT
#define UVC_SAMPLE_UVC_WIDTH         CONFIG_UVC_OUTPUT_WIDTH
#define UVC_SAMPLE_UVC_HEIGHT        CONFIG_UVC_OUTPUT_HEIGHT
#define UVC_SAMPLE_JPEG_MAX_BYTES    (((UVC_SAMPLE_CAMERA_WIDTH * UVC_SAMPLE_CAMERA_HEIGHT) + 1U) / 2U + 2048U)

#if CONFIG_UVC_JPEG_OUTPUT_DECODE || CONFIG_UVC_JPEG_OUTPUT_DECODE_SCALE
#define UVC_SAMPLE_DECODE_OUTPUT 1
#else
#define UVC_SAMPLE_DECODE_OUTPUT 0
#endif

#if CONFIG_UVC_JPEG_OUTPUT_DECODE_SCALE
#define UVC_SAMPLE_DECODE_SCALE_DENOM CONFIG_UVC_JPEG_DECODE_SCALE_DENOM
#else
#define UVC_SAMPLE_DECODE_SCALE_DENOM 1
#endif

#if CONFIG_UVC_JPEG_OUTPUT_ENCODE || \
    (CONFIG_UVC_JPEG_OUTPUT_DIRECT && defined(CONFIG_LISA_CAMERA_DVP_STREAM_JPEG) && \
     CONFIG_LISA_CAMERA_DVP_STREAM_JPEG)
#define UVC_SAMPLE_OUTPUT_MJPEG 1
#else
#define UVC_SAMPLE_OUTPUT_MJPEG 0
#endif

#if (CONFIG_UVC_JPEG_CAPTURE_INTERVAL_MS == 0) && CONFIG_UVC_JPEG_OUTPUT_DIRECT && \
    UVC_SAMPLE_OUTPUT_MJPEG
#define UVC_SAMPLE_DIRECT_CAMERA_TO_UVC 1
#else
#define UVC_SAMPLE_DIRECT_CAMERA_TO_UVC 0
#endif

#if UVC_SAMPLE_DIRECT_CAMERA_TO_UVC
#define UVC_SAMPLE_USE_FRAME_CACHE 0
#else
#define UVC_SAMPLE_USE_FRAME_CACHE 1
#endif

#if CONFIG_UVC_JPEG_OUTPUT_ENCODE
#define UVC_SAMPLE_CAPTURE_FORMAT       UVC_SAMPLE_CAMERA_FORMAT
#define UVC_SAMPLE_OUTPUT_FORMAT        LISA_CAMERA_PIXFMT_JPEG
#define UVC_SAMPLE_CAPTURE_MAX_BYTES    (UVC_SAMPLE_CAMERA_WIDTH * UVC_SAMPLE_CAMERA_HEIGHT * 2U)
#define UVC_SAMPLE_OUTPUT_MAX_BYTES     UVC_SAMPLE_JPEG_MAX_BYTES
#define UVC_SAMPLE_MODE_NAME            "YUV422->HWENC-MJPEG"
#elif UVC_SAMPLE_OUTPUT_MJPEG
#define UVC_SAMPLE_CAPTURE_FORMAT       LISA_CAMERA_PIXFMT_JPEG
#define UVC_SAMPLE_OUTPUT_FORMAT        LISA_CAMERA_PIXFMT_JPEG
#define UVC_SAMPLE_CAPTURE_MAX_BYTES    UVC_SAMPLE_JPEG_MAX_BYTES
#define UVC_SAMPLE_OUTPUT_MAX_BYTES     UVC_SAMPLE_JPEG_MAX_BYTES
#define UVC_SAMPLE_MODE_NAME            "YUV422->MJPEG direct"
#elif UVC_SAMPLE_DECODE_OUTPUT
#define UVC_SAMPLE_CAPTURE_FORMAT       LISA_CAMERA_PIXFMT_JPEG
#define UVC_SAMPLE_OUTPUT_FORMAT        UVC_SAMPLE_RAW_UVC_FORMAT
#define UVC_SAMPLE_CAPTURE_MAX_BYTES    UVC_SAMPLE_JPEG_MAX_BYTES
#define UVC_SAMPLE_OUTPUT_MAX_BYTES     (UVC_SAMPLE_UVC_WIDTH * UVC_SAMPLE_UVC_HEIGHT * 2U)
#if CONFIG_UVC_JPEG_OUTPUT_DECODE_SCALE
#define UVC_SAMPLE_MODE_NAME            "YUV422->MJPEG->HWDEC-DMA2D-SCALE-YUY2"
#else
#define UVC_SAMPLE_MODE_NAME            "YUV422->MJPEG->HWDEC-YUY2"
#endif
#else
#define UVC_SAMPLE_CAPTURE_FORMAT       UVC_SAMPLE_CAMERA_FORMAT
#define UVC_SAMPLE_OUTPUT_FORMAT        UVC_SAMPLE_CAMERA_FORMAT
#define UVC_SAMPLE_CAPTURE_MAX_BYTES    (UVC_SAMPLE_CAMERA_WIDTH * UVC_SAMPLE_CAMERA_HEIGHT * 2U)
#define UVC_SAMPLE_OUTPUT_MAX_BYTES     (UVC_SAMPLE_UVC_WIDTH * UVC_SAMPLE_UVC_HEIGHT * 2U)
#define UVC_SAMPLE_MODE_NAME            "YUV422->YUY2"
#endif

#if CONFIG_UVC_JPEG_CAPTURE_INTERVAL_MS == 0
static void release_camera_frame(camera_frame_t *frame)
{
    if ((frame != NULL) && (frame->func != NULL)) {
        frame->func(frame->func_param);
    }
}
#endif

#if UVC_SAMPLE_DECODE_OUTPUT && \
    (!defined(CONFIG_LISA_CAMERA_DVP_STREAM_JPEG) || !CONFIG_LISA_CAMERA_DVP_STREAM_JPEG)
#error "JPEG decode output modes require CONFIG_LISA_CAMERA_DVP_STREAM_JPEG=y when using camera input"
#endif

#if (CONFIG_UVC_JPEG_OUTPUT_DIRECT || CONFIG_UVC_JPEG_OUTPUT_ENCODE) && \
    ((CONFIG_UVC_OUTPUT_WIDTH != CONFIG_IMAGE_WIDTH) || (CONFIG_UVC_OUTPUT_HEIGHT != CONFIG_IMAGE_HEIGHT))
#error "Direct and encode output modes require UVC output size to match camera input size"
#endif

#if CONFIG_UVC_JPEG_OUTPUT_DIRECT && !UVC_SAMPLE_OUTPUT_MJPEG
static uint8_t clamp_u8(int value)
{
    if (value < 0) {
        return 0;
    }

    if (value > 255) {
        return 255;
    }

    return (uint8_t)value;
}

static void rgb565_to_yuv(uint16_t rgb565, uint8_t *y, uint8_t *u, uint8_t *v)
{
    uint8_t r5 = (uint8_t)((rgb565 >> 11) & 0x1F);
    uint8_t g6 = (uint8_t)((rgb565 >> 5) & 0x3F);
    uint8_t b5 = (uint8_t)(rgb565 & 0x1F);
    uint8_t r = (uint8_t)((r5 << 3) | (r5 >> 2));
    uint8_t g = (uint8_t)((g6 << 2) | (g6 >> 4));
    uint8_t b = (uint8_t)((b5 << 3) | (b5 >> 2));

    *y = clamp_u8(((263 * r) + (516 * g) + (100 * b) + 16384) >> 10);
    *u = clamp_u8(((-151 * r) - (298 * g) + (450 * b) + 131072) >> 10);
    *v = clamp_u8(((450 * r) - (377 * g) - (73 * b) + 131072) >> 10);
}

static uint16_t read_rgb565_be_pixel(const uint8_t *p)
{
    return ((uint16_t)p[0] << 8) | p[1];
}

static void rgb565_frame_to_yuyv422(const uint8_t *rgb565, uint8_t *yuyv, uint32_t pixels)
{
    for (uint32_t i = 0; i + 1 < pixels; i += 2) {
        uint16_t rgb0 = read_rgb565_be_pixel(&rgb565[i * 2]);
        uint16_t rgb1 = read_rgb565_be_pixel(&rgb565[i * 2 + 2]);
        uint8_t y0, u0, v0;
        uint8_t y1, u1, v1;

        rgb565_to_yuv(rgb0, &y0, &u0, &v0);
        rgb565_to_yuv(rgb1, &y1, &u1, &v1);

        *yuyv++ = y0;
        *yuyv++ = (uint8_t)(((uint16_t)u0 + u1) >> 1);
        *yuyv++ = y1;
        *yuyv++ = (uint8_t)(((uint16_t)v0 + v1) >> 1);
    }
}
#endif

#if UVC_SAMPLE_USE_FRAME_CACHE
#define UVC_FRAME_CACHE_SLOT_COUNT 2U

typedef struct {
    uint8_t *buffer;
    uint32_t capacity;
    uint32_t len;
    uint16_t width;
    uint16_t height;
    uint32_t format;
    uint32_t sequence;
    volatile bool in_use;
    bool ready;
} uvc_frame_slot_t;

static uvc_frame_slot_t uvc_frame_slots[UVC_FRAME_CACHE_SLOT_COUNT];
static int32_t uvc_latest_slot = -1;
static uint32_t uvc_frame_sequence = 0;

static uint32_t uvc_repeat_interval_ms(void)
{
    uint32_t fps = CONFIG_IMAGE_FPS;
    uint32_t interval_ms;

    if (fps == 0U) {
        return 100U;
    }

    interval_ms = 1000U / fps;
    if (interval_ms == 0U) {
        interval_ms = 1U;
    }

    return interval_ms;
}

static int32_t uvc_frame_slot_index(const uvc_frame_slot_t *slot)
{
    for (uint32_t i = 0; i < UVC_FRAME_CACHE_SLOT_COUNT; i++) {
        if (slot == &uvc_frame_slots[i]) {
            return (int32_t)i;
        }
    }

    return -1;
}

static int init_uvc_frame_cache(void)
{
    for (uint32_t i = 0; i < UVC_FRAME_CACHE_SLOT_COUNT; i++) {
        uvc_frame_slots[i].buffer = (uint8_t *)psram_malloc_align(32, UVC_SAMPLE_OUTPUT_MAX_BYTES);
        if (uvc_frame_slots[i].buffer == NULL) {
            LISA_LOGE(TAG, "UVC frame cache alloc failed: index=%u size=%u",
                      (unsigned int)i,
                      (unsigned int)UVC_SAMPLE_OUTPUT_MAX_BYTES);

            for (uint32_t j = 0; j < i; j++) {
                psram_free(uvc_frame_slots[j].buffer);
                uvc_frame_slots[j].buffer = NULL;
            }
            return -1;
        }
        uvc_frame_slots[i].capacity = UVC_SAMPLE_OUTPUT_MAX_BYTES;
        uvc_frame_slots[i].in_use = false;
        uvc_frame_slots[i].ready = false;
    }

    LISA_LOGI(TAG, "UVC frame cache initialized: count=%u size=%u repeat_interval=%u ms",
              (unsigned int)UVC_FRAME_CACHE_SLOT_COUNT,
              (unsigned int)UVC_SAMPLE_OUTPUT_MAX_BYTES,
              (unsigned int)uvc_repeat_interval_ms());

    return 0;
}

static uvc_frame_slot_t *acquire_cache_update_slot(void)
{
    uvc_frame_slot_t *slot = NULL;
    int32_t latest;

    taskENTER_CRITICAL();
    latest = uvc_latest_slot;
    for (uint32_t i = 0; i < UVC_FRAME_CACHE_SLOT_COUNT; i++) {
        if (((int32_t)i != latest) &&
            (uvc_frame_slots[i].buffer != NULL) &&
            !uvc_frame_slots[i].in_use) {
            slot = &uvc_frame_slots[i];
            break;
        }
    }

    if (slot == NULL) {
        for (uint32_t i = 0; i < UVC_FRAME_CACHE_SLOT_COUNT; i++) {
            if ((uvc_frame_slots[i].buffer != NULL) && !uvc_frame_slots[i].in_use) {
                slot = &uvc_frame_slots[i];
                break;
            }
        }
    }

    if (slot != NULL) {
        slot->in_use = true;
        slot->ready = false;
    }
    taskEXIT_CRITICAL();

    return slot;
}

static void release_cache_slot(void *data)
{
    uvc_frame_slot_t *slot = (uvc_frame_slot_t *)data;

    if (slot == NULL) {
        return;
    }

    taskENTER_CRITICAL();
    slot->in_use = false;
    taskEXIT_CRITICAL();
}

static void publish_cache_slot(uvc_frame_slot_t *slot,
                               uint32_t len,
                               uint16_t width,
                               uint16_t height,
                               uint32_t format)
{
    int32_t index = uvc_frame_slot_index(slot);

    taskENTER_CRITICAL();
    slot->len = len;
    slot->width = width;
    slot->height = height;
    slot->format = format;
    slot->sequence = ++uvc_frame_sequence;
    slot->ready = true;
    slot->in_use = false;
    uvc_latest_slot = index;
    taskEXIT_CRITICAL();

    LISA_LOGI(TAG, "UVC cache updated: seq=%u len=%u %ux%u fmt=%u",
              (unsigned int)slot->sequence,
              (unsigned int)len,
              (unsigned int)width,
              (unsigned int)height,
              (unsigned int)format);
}

static bool acquire_latest_cache_frame(video_info_t *video_info, uint32_t *sequence)
{
    bool ok = false;
    int32_t index;
    uvc_frame_slot_t *slot;

    if ((video_info == NULL) || (sequence == NULL)) {
        return false;
    }

    taskENTER_CRITICAL();
    index = uvc_latest_slot;
    if ((index >= 0) && (index < (int32_t)UVC_FRAME_CACHE_SLOT_COUNT)) {
        slot = &uvc_frame_slots[index];
        if ((slot->buffer != NULL) && slot->ready && !slot->in_use && (slot->len != 0U)) {
            slot->in_use = true;
            video_info->data = slot->buffer;
            video_info->len = slot->len;
            video_info->width = slot->width;
            video_info->height = slot->height;
            video_info->format = slot->format;
            video_info->func = release_cache_slot;
            video_info->func_param = slot;
            *sequence = slot->sequence;
            ok = true;
        }
    }
    taskEXIT_CRITICAL();

    return ok;
}

#if CONFIG_UVC_JPEG_OUTPUT_ENCODE
static lisa_jpeg_encoder_t uvc_jpeg_encoder;

static int init_hardware_jpeg_encoder(void)
{
    lisa_jpeg_encoder_cfg_t cfg = {
        .width = UVC_SAMPLE_CAMERA_WIDTH,
        .height = UVC_SAMPLE_CAMERA_HEIGHT,
        .input_format = LISA_JPEG_PIXEL_FORMAT_YUV422,
        .quality = CONFIG_UVC_JPEG_ENCODE_QUALITY,
    };

    return lisa_jpeg_encoder_init(&uvc_jpeg_encoder, &cfg);
}

static int cache_encoded_frame_for_uvc(camera_frame_t *frame)
{
    uvc_frame_slot_t *slot;
    uint32_t raw_frame_len;
    uint32_t jpeg_len;

    if (frame == NULL) {
        return -1;
    }

    raw_frame_len = (uint32_t)frame->width * frame->height * 2U;
    if (frame->length < raw_frame_len) {
        LISA_LOGW(TAG, "drop short raw frame: len=%u expected=%u",
                  (unsigned int)frame->length,
                  (unsigned int)raw_frame_len);
        return -1;
    }

    slot = acquire_cache_update_slot();
    if (slot == NULL) {
        LISA_LOGW(TAG, "drop raw frame: no free JPEG cache slot");
        return -1;
    }

    jpeg_len = slot->capacity;
    if (lisa_jpeg_encode(&uvc_jpeg_encoder,
                         frame->buffer,
                         slot->buffer,
                         &jpeg_len) != 0 || jpeg_len == 0U || jpeg_len > slot->capacity) {
        LISA_LOGW(TAG, "drop raw frame: JPEG encode failed len=%u cap=%u",
                  (unsigned int)jpeg_len,
                  (unsigned int)slot->capacity);
        release_cache_slot(slot);
        return -1;
    }

    HAL_FlushDCache_by_Addr((uint32_t *)slot->buffer, jpeg_len);
    publish_cache_slot(slot,
                       jpeg_len,
                       frame->width,
                       frame->height,
                       UVC_SAMPLE_OUTPUT_FORMAT);
    LISA_LOGI(TAG, "JPEG frame encoded: raw=%u jpeg=%u quality=%u",
              (unsigned int)raw_frame_len,
              (unsigned int)jpeg_len,
              (unsigned int)CONFIG_UVC_JPEG_ENCODE_QUALITY);

    return 0;
}
#endif

#if UVC_SAMPLE_DECODE_OUTPUT
static lisa_jpeg_decoder_t uvc_jpeg_decoder;

static int init_hardware_jpeg_decoder(void)
{
    lisa_jpeg_decode_cfg_t cfg = {
        .scale = (UVC_SAMPLE_DECODE_SCALE_DENOM == 1) ?
                 LISA_JPEG_SCALE_NONE :
                 (lisa_jpeg_scale_t)UVC_SAMPLE_DECODE_SCALE_DENOM,
        .out_format = LISA_JPEG_PIXEL_FORMAT_YUY2,
        .gpdma_in_ch = (csk_gpdma_ch_t)CONFIG_LISA_JPEG_DECODE_GPDMA_IN_CH,
        .gpdma_out_ch = (csk_gpdma_ch_t)CONFIG_LISA_JPEG_DECODE_GPDMA_OUT_CH,
        .full_frame_dma = (CONFIG_UVC_JPEG_OUTPUT_DECODE_SCALE &&
                           CONFIG_UVC_JPEG_DECODE_SCALE_FULL_FRAME) ?
                          LISA_JPEG_FULL_FRAME_DMA_ENABLE :
                          LISA_JPEG_FULL_FRAME_DMA_DISABLE,
        .dma2d_strip_mcu_rows = CONFIG_UVC_JPEG_DECODE_DMA2D_STRIP_MCU_ROWS,
        .dma2d_ch = (csk_dma2d_ch_t)CONFIG_LISA_JPEG_DECODE_DMA2D_CH,
    };

    if ((UVC_SAMPLE_CAMERA_WIDTH / UVC_SAMPLE_DECODE_SCALE_DENOM) != UVC_SAMPLE_UVC_WIDTH ||
        (UVC_SAMPLE_CAMERA_HEIGHT / UVC_SAMPLE_DECODE_SCALE_DENOM) != UVC_SAMPLE_UVC_HEIGHT) {
        LISA_LOGE(TAG, "invalid decode scale: camera=%ux%u scale=1/%u uvc=%ux%u",
                  (unsigned int)UVC_SAMPLE_CAMERA_WIDTH,
                  (unsigned int)UVC_SAMPLE_CAMERA_HEIGHT,
                  (unsigned int)UVC_SAMPLE_DECODE_SCALE_DENOM,
                  (unsigned int)UVC_SAMPLE_UVC_WIDTH,
                  (unsigned int)UVC_SAMPLE_UVC_HEIGHT);
        return -1;
    }

    return lisa_jpeg_decoder_init(&uvc_jpeg_decoder, &cfg);
}

static int cache_decoded_frame_for_uvc(camera_frame_t *frame)
{
    uvc_frame_slot_t *slot = acquire_cache_update_slot();
    uint16_t out_width = 0U;
    uint16_t out_height = 0U;

    if (slot == NULL) {
        LISA_LOGW(TAG, "drop JPEG frame: no free UVC cache slot");
        return -1;
    }

    if (lisa_jpeg_decode(&uvc_jpeg_decoder,
                         frame->buffer,
                         frame->length,
                         slot->buffer,
                         slot->capacity,
                         &out_width,
                         &out_height) != 0) {
        LISA_LOGW(TAG, "drop JPEG frame: decode failed len=%u", (unsigned int)frame->length);
        release_cache_slot(slot);
        return -1;
    }

    if (out_width != UVC_SAMPLE_UVC_WIDTH || out_height != UVC_SAMPLE_UVC_HEIGHT) {
        LISA_LOGW(TAG, "drop JPEG frame: unexpected decoded size %ux%u, expect %ux%u",
                  (unsigned int)out_width,
                  (unsigned int)out_height,
                  (unsigned int)UVC_SAMPLE_UVC_WIDTH,
                  (unsigned int)UVC_SAMPLE_UVC_HEIGHT);
        release_cache_slot(slot);
        return -1;
    }

    publish_cache_slot(slot, UVC_SAMPLE_OUTPUT_MAX_BYTES, out_width, out_height, UVC_SAMPLE_OUTPUT_FORMAT);

    return 0;
}
#endif

#if CONFIG_UVC_JPEG_OUTPUT_DIRECT
static int cache_raw_or_jpeg_frame_for_uvc(camera_frame_t *frame)
{
    uvc_frame_slot_t *slot;
    uint32_t frame_len;

    if (frame == NULL) {
        return -1;
    }

    slot = acquire_cache_update_slot();
    if (slot == NULL) {
        LISA_LOGW(TAG, "drop frame: no free UVC cache slot");
        return -1;
    }

#if !UVC_SAMPLE_OUTPUT_MJPEG
    uint32_t pixels;

    pixels = (uint32_t)frame->width * frame->height;
    if ((pixels & 1U) != 0U) {
        LISA_LOGW(TAG, "drop raw frame with odd pixel count:%u", (unsigned int)pixels);
        release_cache_slot(slot);
        return -1;
    }

    frame_len = pixels * 2U;
    if ((frame->length < frame_len) || (frame_len > slot->capacity)) {
        LISA_LOGW(TAG, "drop raw frame: len=%u expected=%u cap=%u",
                  (unsigned int)frame->length,
                  (unsigned int)frame_len,
                  (unsigned int)slot->capacity);
        release_cache_slot(slot);
        return -1;
    }

    if (frame->format == UVC_SAMPLE_RAW_UVC_FORMAT) {
        memcpy(slot->buffer, frame->buffer, frame_len);
    } else if (frame->format == LISA_CAMERA_PIXFMT_RGB565) {
        rgb565_frame_to_yuyv422(frame->buffer, slot->buffer, pixels);
    } else {
        LISA_LOGW(TAG, "drop unsupported raw frame format:%u", (unsigned int)frame->format);
        release_cache_slot(slot);
        return -1;
    }

    publish_cache_slot(slot, frame_len, frame->width, frame->height, UVC_SAMPLE_OUTPUT_FORMAT);
#else
    frame_len = frame->length;
    if (frame_len > slot->capacity) {
        LISA_LOGW(TAG, "drop oversized %s frame: len=%u cap=%u",
                  UVC_SAMPLE_MODE_NAME,
                  (unsigned int)frame_len,
                  (unsigned int)UVC_SAMPLE_OUTPUT_MAX_BYTES);
        release_cache_slot(slot);
        return -1;
    }

    memcpy(slot->buffer, frame->buffer, frame_len);
    publish_cache_slot(slot, frame_len, frame->width, frame->height, UVC_SAMPLE_OUTPUT_FORMAT);
    LISA_LOGI(TAG, "MJPEG cached directly: len=%u %ux%u head=%02x%02x tail=%02x%02x",
              (unsigned int)frame_len,
              (unsigned int)frame->width,
              (unsigned int)frame->height,
              frame_len >= 2U ? slot->buffer[0] : 0U,
              frame_len >= 2U ? slot->buffer[1] : 0U,
              frame_len >= 2U ? slot->buffer[frame_len - 2U] : 0U,
              frame_len >= 2U ? slot->buffer[frame_len - 1U] : 0U);
#endif

    return 0;
}
#endif

static int cache_processed_frame_for_uvc(camera_frame_t *frame)
{
#if CONFIG_UVC_JPEG_OUTPUT_ENCODE
    return cache_encoded_frame_for_uvc(frame);
#elif UVC_SAMPLE_DECODE_OUTPUT
    return cache_decoded_frame_for_uvc(frame);
#else
    return cache_raw_or_jpeg_frame_for_uvc(frame);
#endif
}
#endif

#if UVC_SAMPLE_DIRECT_CAMERA_TO_UVC
static int send_camera_frame_direct_to_uvc(camera_frame_t *frame)
{
    video_info_t video_info;

    if (frame == NULL) {
        return -1;
    }

    if (!uvc_stream_ready()) {
        return -1;
    }

    video_info.data = frame->buffer;
    video_info.len = frame->length;
    video_info.width = frame->width;
    video_info.height = frame->height;
    video_info.format = frame->format;
    video_info.func = frame->func;
    video_info.func_param = frame->func_param;

    return uvc_stream_send_data(&video_info);
}
#endif

#if UVC_SAMPLE_USE_FRAME_CACHE
static void uvc_repeat_task(void *arg)
{
    TickType_t interval_ticks = pdMS_TO_TICKS(uvc_repeat_interval_ms());
    uint32_t last_log_sequence = 0U;

    (void)arg;

    if (interval_ticks == 0U) {
        interval_ticks = 1U;
    }

    LISA_LOGI(TAG, "UVC repeat task started: interval=%u ms",
              (unsigned int)uvc_repeat_interval_ms());

    while (1) {
        video_info_t video_info;
        uint32_t sequence = 0U;

        if (!uvc_stream_ready()) {
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }

        if (!acquire_latest_cache_frame(&video_info, &sequence)) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }

        if (sequence != last_log_sequence) {
            LISA_LOGI(TAG, "UVC streaming cached frame: seq=%u len=%u",
                      (unsigned int)sequence,
                      (unsigned int)video_info.len);
            last_log_sequence = sequence;
        }

        if (uvc_stream_send_data(&video_info) != 0) {
            video_info.func(video_info.func_param);
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }

        vTaskDelay(interval_ticks);
    }
}

static int start_uvc_repeat_task(void)
{
    BaseType_t ret;

    ret = xTaskCreate(uvc_repeat_task,
                      "uvc_repeat",
                      4096,
                      NULL,
                      configMAX_PRIORITIES - 2,
                      NULL);
    if (ret != pdPASS) {
        LISA_LOGE(TAG, "Failed to create UVC repeat task");
        return -1;
    }

    return 0;
}
#endif

static bool camera_frame_supported(const camera_frame_t *frame, const char *tag, uint32_t seq)
{
    if ((frame == NULL) ||
        (frame->buffer == NULL) ||
        (frame->length == 0U) ||
        (frame->format != UVC_SAMPLE_CAPTURE_FORMAT) ||
        (frame->width != UVC_SAMPLE_CAMERA_WIDTH) ||
        (frame->height != UVC_SAMPLE_CAMERA_HEIGHT)) {
        LISA_LOGW(TAG, "%s unsupported frame: seq=%u buf=0x%p len=%u fmt=%u %ux%u",
                  tag,
                  (unsigned int)seq,
                  frame != NULL ? frame->buffer : NULL,
                  frame != NULL ? (unsigned int)frame->length : 0U,
                  frame != NULL ? (unsigned int)frame->format : 0U,
                  frame != NULL ? (unsigned int)frame->width : 0U,
                  frame != NULL ? (unsigned int)frame->height : 0U);
        return false;
    }

    if (frame->length > UVC_SAMPLE_CAPTURE_MAX_BYTES) {
        LISA_LOGW(TAG, "%s oversized frame: seq=%u len=%u max=%u",
                  tag,
                  (unsigned int)seq,
                  (unsigned int)frame->length,
                  (unsigned int)UVC_SAMPLE_CAPTURE_MAX_BYTES);
        return false;
    }

    return true;
}

#if CONFIG_UVC_JPEG_CAPTURE_INTERVAL_MS == 0
static void on_frame_captured(camera_frame_t *frame, void *user_data)
{
    (void)user_data;

    if (frame == NULL) {
        return;
    }

    LISA_LOGD(TAG, "camera buf:0x%p, len: %d, w:%d, h:%d, f:%d", 
                    frame->buffer, 
                    frame->length,
                    frame->width,
                    frame->height,
                    frame->format);

    if (!camera_frame_supported(frame, "continuous camera", 0U)) {
        release_camera_frame(frame);
        return;
    }

#if UVC_SAMPLE_DIRECT_CAMERA_TO_UVC
    if (send_camera_frame_direct_to_uvc(frame) != 0) {
        release_camera_frame(frame);
        return;
    }

    LISA_LOGD(TAG, "%s frame queued: len=%u",
              UVC_SAMPLE_MODE_NAME,
              (unsigned int)frame->length);
#else
    if (cache_processed_frame_for_uvc(frame) != 0) {
        release_camera_frame(frame);
        return;
    }

    release_camera_frame(frame);

    LISA_LOGD(TAG, "%s frame cached", UVC_SAMPLE_MODE_NAME);
#endif
}
#endif

#if CONFIG_UVC_JPEG_CAPTURE_INTERVAL_MS > 0
static int capture_interval_frame(uint8_t *copy_buf, uint32_t seq)
{
    camera_frame_t frame;
    int ret;

    ret = video_camera_capture_one_copy(&frame,
                                        copy_buf,
                                        UVC_SAMPLE_CAPTURE_MAX_BYTES,
                                        CONFIG_UVC_JPEG_CAMERA_WARMUP_FRAME_COUNT);
    if (ret != 0) {
        LISA_LOGE(TAG, "Interval camera capture failed: seq=%u ret=%d",
                  (unsigned int)seq,
                  ret);
        return ret;
    }

    if (!camera_frame_supported(&frame, "interval camera", seq)) {
        return -1;
    }

    ret = cache_processed_frame_for_uvc(&frame);
    if (ret != 0) {
        LISA_LOGE(TAG, "Interval camera frame process/cache failed: seq=%u ret=%d len=%u",
                  (unsigned int)seq,
                  ret,
                  (unsigned int)frame.length);
        return ret;
    }

    LISA_LOGI(TAG, "Interval camera frame cached: seq=%u len=%u %ux%u -> %ux%u fmt=%u",
              (unsigned int)seq,
              (unsigned int)frame.length,
              (unsigned int)frame.width,
              (unsigned int)frame.height,
              (unsigned int)UVC_SAMPLE_UVC_WIDTH,
              (unsigned int)UVC_SAMPLE_UVC_HEIGHT,
              (unsigned int)UVC_SAMPLE_OUTPUT_FORMAT);

    return 0;
}

static void interval_camera_capture_task(void *arg)
{
    uint8_t *copy_buf = (uint8_t *)psram_malloc_align(32, UVC_SAMPLE_CAPTURE_MAX_BYTES);
    TickType_t interval_ticks = pdMS_TO_TICKS(CONFIG_UVC_JPEG_CAPTURE_INTERVAL_MS);
    uint32_t seq = 0U;

    (void)arg;

    if (copy_buf == NULL) {
        LISA_LOGE(TAG, "Interval camera copy buffer alloc failed: size=%u",
                  (unsigned int)UVC_SAMPLE_CAPTURE_MAX_BYTES);
        vTaskDelete(NULL);
        return;
    }

    if (interval_ticks == 0U) {
        interval_ticks = 1U;
    }

    LISA_LOGI(TAG, "Interval camera capture task started: interval=%u ms warmup=%u copy_size=%u",
              (unsigned int)CONFIG_UVC_JPEG_CAPTURE_INTERVAL_MS,
              (unsigned int)CONFIG_UVC_JPEG_CAMERA_WARMUP_FRAME_COUNT,
              (unsigned int)UVC_SAMPLE_CAPTURE_MAX_BYTES);

    while (1) {
        seq++;
        (void)capture_interval_frame(copy_buf, seq);
        vTaskDelay(interval_ticks);
    }
}

static int start_interval_camera_capture_task(void)
{
    BaseType_t ret;

    ret = xTaskCreate(interval_camera_capture_task,
                      "uvc_cam_interval",
                      4096,
                      NULL,
                      configMAX_PRIORITIES - 2,
                      NULL);
    if (ret != pdPASS) {
        LISA_LOGE(TAG, "Failed to create interval camera capture task");
        return -1;
    }

    return 0;
}
#endif

int main(void)
{
    int ret;

    LISA_LOGI(TAG, "=== Camera UVC Streaming Demo");
    LISA_LOGI(TAG, "Camera input: %dx%d, UVC output: %dx%d @ %d fps, format=%s, max=%u bytes",
              UVC_SAMPLE_CAMERA_WIDTH,
              UVC_SAMPLE_CAMERA_HEIGHT,
              UVC_SAMPLE_UVC_WIDTH,
              UVC_SAMPLE_UVC_HEIGHT,
              CONFIG_IMAGE_FPS,
              UVC_SAMPLE_MODE_NAME,
              (unsigned int)UVC_SAMPLE_OUTPUT_MAX_BYTES);

#if UVC_SAMPLE_DECODE_OUTPUT
    LISA_LOGI(TAG, "JPEG decode path: scale=1/%u dma2d_mode=%s strip_mcu_rows=%u",
              (unsigned int)UVC_SAMPLE_DECODE_SCALE_DENOM,
              (CONFIG_UVC_JPEG_OUTPUT_DECODE_SCALE && CONFIG_UVC_JPEG_DECODE_SCALE_FULL_FRAME) ?
                  "full-frame" : "stream",
              (unsigned int)CONFIG_UVC_JPEG_DECODE_DMA2D_STRIP_MCU_ROWS);
#endif

#if !UVC_SAMPLE_DIRECT_CAMERA_TO_UVC
    if (init_uvc_frame_cache() != 0) {
        return -1;
    }
#endif

#if UVC_SAMPLE_DECODE_OUTPUT
    if (init_hardware_jpeg_decoder() != 0) {
        return -1;
    }
#endif

#if CONFIG_UVC_JPEG_OUTPUT_ENCODE
    if (init_hardware_jpeg_encoder() != 0) {
        LISA_LOGE(TAG, "JPEG encoder init failed");
        return -1;
    }
#endif

    /*
     * CONFIG_IMAGE_WIDTH/HEIGHT is the camera DVP output size. In
     * decode-scale mode, CONFIG_UVC_OUTPUT_WIDTH/HEIGHT is the final UVC size.
     */
    camera_config_t config = {
        .output_width = CONFIG_IMAGE_WIDTH,
        .output_height = CONFIG_IMAGE_HEIGHT,
        .format = UVC_SAMPLE_CAMERA_FORMAT,
    };
    ret = video_camera_init(&config);
    if (ret != 0) {
        LISA_LOGE(TAG, "Camera init failed");
        return -1;
    }

    ret = uvc_stream_init();
    if (ret != 0) {
        LISA_LOGE(TAG, "UVC init failed");
        return -1;
    }

#if CONFIG_UVC_JPEG_CAPTURE_INTERVAL_MS > 0
    ret = start_uvc_repeat_task();
    if (ret != 0) {
        return -1;
    }

    LISA_LOGW(TAG, "UVC interval camera capture enabled: interval=%u ms warmup=%u",
              (unsigned int)CONFIG_UVC_JPEG_CAPTURE_INTERVAL_MS,
              (unsigned int)CONFIG_UVC_JPEG_CAMERA_WARMUP_FRAME_COUNT);
    ret = start_interval_camera_capture_task();
    if (ret != 0) {
        return -1;
    }

    LISA_LOGI(TAG, "UVC interval camera streaming started");
#else
#if !UVC_SAMPLE_DIRECT_CAMERA_TO_UVC
    ret = start_uvc_repeat_task();
    if (ret != 0) {
        return -1;
    }
#endif

    ret = video_camera_register_callback(on_frame_captured, NULL);
    if (ret != 0) {
        return -1;
    }

    ret = video_camera_start_capture();
    if (ret != 0) {
        LISA_LOGE(TAG, "Camera start failed");
        return -1;
    }

    LISA_LOGI(TAG, "Camera capture started");
#endif

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(5000));
    }

    return 0;
}
