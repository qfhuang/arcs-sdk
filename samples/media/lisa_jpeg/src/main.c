/*
 * Copyright (c) 2025, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file main.c
 * @brief LISA JPEG 硬件解码示例
 */

#define LOG_TAG "lisa_jpeg_sample"
#include <lisa_log.h>

#include <stdint.h>
#include <string.h>

#include "lisa_jpeg.h"
#include "sample_jpeg.h"
#include "systick.h"
#include "sysheap.h"

#define SAMPLE_JPEG_WIDTH     600U
#define SAMPLE_JPEG_HEIGHT    600U
#define RGB565_OUTPUT_BYTES   \
    (SAMPLE_JPEG_WIDTH * SAMPLE_JPEG_HEIGHT * sizeof(uint16_t))
#define OUTPUT_BUFFER_ALIGN   32U

static lisa_jpeg_decoder_t decoder;

int main(int argc, char **argv)
{
    lisa_jpeg_decode_cfg_t cfg = {
        .scale = LISA_JPEG_SCALE_NONE,
        .out_format = LISA_JPEG_PIXEL_FORMAT_RGB565,
        .gpdma_in_ch =
            (csk_gpdma_ch_t)CONFIG_LISA_JPEG_DECODE_GPDMA_IN_CH,
        .gpdma_out_ch =
            (csk_gpdma_ch_t)CONFIG_LISA_JPEG_DECODE_GPDMA_OUT_CH,
        .full_frame_dma = LISA_JPEG_FULL_FRAME_DMA_ENABLE,
        .dma2d_strip_mcu_rows = 1U,
        .dma2d_ch = (csk_dma2d_ch_t)CONFIG_LISA_JPEG_DECODE_DMA2D_CH,
    };
    uint16_t *rgb565_output = NULL;
    uint16_t width = 0U;
    uint16_t height = 0U;
    uint32_t decode_start_us;
    uint32_t decode_elapsed_us;
    int32_t ret;

    (void)argc;
    (void)argv;

    LOGI("LISA JPEG hardware decode sample");
    LOGI("Input JPEG: NASA-clean.jpg, %u bytes, expected %u x %u",
         sample_jpeg_len,
         SAMPLE_JPEG_WIDTH,
         SAMPLE_JPEG_HEIGHT);

    memset(&decoder, 0, sizeof(decoder));

    rgb565_output = (uint16_t *)psram_malloc_align(OUTPUT_BUFFER_ALIGN,
                                                   RGB565_OUTPUT_BYTES);
    if (rgb565_output == NULL) {
        LOGE("RGB565 output buffer allocation failed: %u bytes",
             RGB565_OUTPUT_BYTES);
        return -1;
    }
    memset(rgb565_output, 0, RGB565_OUTPUT_BYTES);

    ret = lisa_jpeg_decoder_init(&decoder, &cfg);
    if (ret != 0) {
        LOGE("Hardware JPEG decoder init failed: %d", (int)ret);
        psram_free(rgb565_output);
        return -1;
    }

    decode_start_us = SysTick_Time();
    ret = lisa_jpeg_decode(&decoder,
                           sample_jpeg,
                           sample_jpeg_len,
                           (uint8_t *)rgb565_output,
                           RGB565_OUTPUT_BYTES,
                           &width,
                           &height);
    decode_elapsed_us = SysTick_Time() - decode_start_us;
    lisa_jpeg_decoder_deinit(&decoder);

    LOGI("Hardware JPEG decode time: %u us", decode_elapsed_us);
    if (ret != 0) {
        LOGE("Hardware JPEG decode failed: %d", (int)ret);
        psram_free(rgb565_output);
        return -1;
    }

    if (width != SAMPLE_JPEG_WIDTH || height != SAMPLE_JPEG_HEIGHT) {
        LOGE("Unexpected image dimensions: %u x %u",
             (unsigned int)width,
             (unsigned int)height);
        psram_free(rgb565_output);
        return -1;
    }

    LOGI("Hardware JPEG decode completed successfully");
    LOGI("Image dimensions: %u x %u, first RGB565 pixel: 0x%04x",
         (unsigned int)width,
         (unsigned int)height,
         (unsigned int)rgb565_output[0]);

    psram_free(rgb565_output);
    return 0;
}
