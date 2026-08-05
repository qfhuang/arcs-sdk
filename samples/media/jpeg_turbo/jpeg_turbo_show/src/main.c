
/*
 * @file main.c
 * @brief 使用 libjpeg-turbo, 解码 JPEG 图像并显示到 LCD
 * @version 0.1
 * @date 2025-11-26
 *
 * Copyright (c) 2025, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdio.h>
#include <stdint.h>

#include "FreeRTOS.h"
#include "task.h"
#include "heap_private.h"

#include "display_port.h"
#include "jpeglib.h" /* libjpeg-turbo 原生 API */

/* CMake selects the board-specific embedded JPEG without board conditionals here. */
#ifndef SAMPLE_JPEG_HEADER
#define SAMPLE_JPEG_HEADER "sample_jpeg.h"
#endif
#include SAMPLE_JPEG_HEADER

#define LOG_TAG "sample_display"
#include <lisa_log.h>

/**
 * @brief 使用原生 libjpeg API 解码 JPEG 为 RGB565
 * @param jpeg_data JPEG 数据指针
 * @param jpeg_size JPEG 数据大小
 * @param output_buf 返回从 PSRAM 分配的 RGB565 缓冲区，由调用者释放
 * @param width 返回图像宽度
 * @param height 返回图像高度
 * @return 0:成功, -1:失败
 *
 * @note libjpeg-turbo 原生支持 JCS_RGB565,可直接解码为 RGB565
 */
static int decode_jpeg_to_rgb565(const unsigned char *jpeg_data, unsigned long jpeg_size, unsigned char **output_buf,
                                 int *width, int *height)
{
    struct jpeg_decompress_struct cinfo;
    struct jpeg_error_mgr jerr;
    JSAMPROW row_pointer[1];
    size_t row_stride;
    unsigned char *decoded_pixels = NULL;
    TickType_t t0, t1;
    uint32_t ms_create = 0, ms_memsrc = 0, ms_read_header = 0, ms_start = 0, ms_scanlines = 0, ms_finish = 0,
             ms_destroy = 0;

    if (!jpeg_data || !jpeg_size || !output_buf || !width || !height) {
        return -1;
    }
    *output_buf = NULL;

    /* 初始化 JPEG 解压缩对象 */
    cinfo.err = jpeg_std_error(&jerr);
    t0 = xTaskGetTickCount();
    jpeg_create_decompress(&cinfo);
    t1 = xTaskGetTickCount();
    ms_create = (t1 - t0) * portTICK_PERIOD_MS;

    /* 设置输入源 (从内存) */
    t0 = xTaskGetTickCount();
    jpeg_mem_src(&cinfo, jpeg_data, jpeg_size);
    t1 = xTaskGetTickCount();
    ms_memsrc = (t1 - t0) * portTICK_PERIOD_MS;

    /* 读取 JPEG 头信息 */
    t0 = xTaskGetTickCount();
    if (jpeg_read_header(&cinfo, TRUE) != JPEG_HEADER_OK) {
        t1 = xTaskGetTickCount();
        ms_read_header = (t1 - t0) * portTICK_PERIOD_MS;
        LOGE("Failed to read JPEG header");
        jpeg_destroy_decompress(&cinfo);
        return -1;
    }
    t1 = xTaskGetTickCount();
    ms_read_header = (t1 - t0) * portTICK_PERIOD_MS;

    // LOGI("JPEG Info: %dx%d, color_space=%d, num_components=%d",
    //      cinfo.image_width, cinfo.image_height,
    //      cinfo.jpeg_color_space, cinfo.num_components);

    /* 直接解码为 RGB565 (libjpeg-turbo 原生支持) */
    cinfo.out_color_space = JCS_RGB565;
    cinfo.dither_mode = JDITHER_NONE;

    /* 禁用色彩量化 */
    cinfo.quantize_colors = FALSE;
    cinfo.do_fancy_upsampling = TRUE;
    cinfo.do_block_smoothing = FALSE;

    /* 开始解压缩 */
    t0 = xTaskGetTickCount();
    jpeg_start_decompress(&cinfo);
    t1 = xTaskGetTickCount();
    ms_start = (t1 - t0) * portTICK_PERIOD_MS;

    *width = cinfo.output_width;
    *height = cinfo.output_height;
    if (!cinfo.output_width || !cinfo.output_height ||
        cinfo.output_height > SIZE_MAX / cinfo.output_width / sizeof(uint16_t)) {
        LOGE("Invalid decoded image size: %ux%u", (unsigned int)cinfo.output_width,
             (unsigned int)cinfo.output_height);
        jpeg_abort_decompress(&cinfo);
        jpeg_destroy_decompress(&cinfo);
        return -1;
    }

    size_t image_size = (size_t)cinfo.output_width * cinfo.output_height * sizeof(uint16_t);
    decoded_pixels = (unsigned char *)exram_malloc(32, image_size);
    if (!decoded_pixels) {
        LOGE("Failed to allocate RGB565 image buffer (%u bytes)", (unsigned int)image_size);
        jpeg_abort_decompress(&cinfo);
        jpeg_destroy_decompress(&cinfo);
        return -1;
    }
    row_stride = (size_t)cinfo.output_width * sizeof(uint16_t);

    /* 逐行解码直接输出到 RGB565 */
    t0 = xTaskGetTickCount();
    while (cinfo.output_scanline < cinfo.output_height) {
        row_pointer[0] = &decoded_pixels[cinfo.output_scanline * row_stride];
        jpeg_read_scanlines(&cinfo, row_pointer, 1);
    }
    t1 = xTaskGetTickCount();
    ms_scanlines = (t1 - t0) * portTICK_PERIOD_MS;
#if 0
    LOGI("Decoded to RGB565: %dx%d", *width, *height);

    /* 打印前几个像素用于调试 */
    LOGI("First 5 pixels RGB565 (little-endian):");
    uint16_t *pixels = (uint16_t *)decoded_pixels;
    for (int p = 0; p < 5 && p < (*width) * (*height); p++) {
        uint16_t rgb565 = pixels[p];
        /* 从小端序提取 RGB 分量 */
        uint8_t r = ((rgb565 >> 11) & 0x1F) << 3;  /* R5 -> R8 */
        uint8_t g = ((rgb565 >> 5) & 0x3F) << 2;   /* G6 -> G8 */
        uint8_t b = (rgb565 & 0x1F) << 3;          /* B5 -> B8 */
        LOGI("  Pixel[%d]: RGB565=0x%04X (R=%d G=%d B=%d)", p, rgb565, r, g, b);
    }
#endif
    /* 完成解压缩 */
    t0 = xTaskGetTickCount();
    jpeg_finish_decompress(&cinfo);
    t1 = xTaskGetTickCount();
    ms_finish = (t1 - t0) * portTICK_PERIOD_MS;

    t0 = xTaskGetTickCount();
    jpeg_destroy_decompress(&cinfo);
    t1 = xTaskGetTickCount();
    ms_destroy = (t1 - t0) * portTICK_PERIOD_MS;

    *output_buf = decoded_pixels;

    LOGI("libjpeg API time(ms): create=%u, mem_src=%u, read_header=%u, start=%u, read_scanlines=%u, finish=%u, "
         "destroy=%u",
         ms_create, ms_memsrc, ms_read_header, ms_start, ms_scanlines, ms_finish, ms_destroy);

    return 0;
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    uint8_t *image_buf = NULL;
    int jpeg_width = 0, jpeg_height = 0;
    int ret;

    LOGI("==============================================");
    LOGI("  JPEG Decode and Display Demo");
    LOGI("==============================================\n");

    ret = display_port_init();
    if (ret != 0) {
        LOGE("Display initialization failed");
        return -1;
    }
    LOGI("Display initialized successfully");

    /* 解码 JPEG 为 RGB565 */
    LOGI("Decoding JPEG (%u bytes)...", sample_jpeg_len);

    TickType_t decode_start = xTaskGetTickCount();
    ret = decode_jpeg_to_rgb565(sample_jpeg, sample_jpeg_len, &image_buf, &jpeg_width, &jpeg_height);
    TickType_t decode_end = xTaskGetTickCount();
    uint32_t decode_time_ms = (decode_end - decode_start) * portTICK_PERIOD_MS;

    if (ret < 0) {
        LOGE("JPEG decode failed (time: %u ms)", decode_time_ms);
        exram_free(image_buf);
        return -1;
    }

    LOGI("JPEG decoded successfully: %dx%d, time: %u ms", jpeg_width, jpeg_height, decode_time_ms);

    LOGI("Displaying image to LCD...");
    ret = display_port_show_rgb565(image_buf, (uint16_t)jpeg_width, (uint16_t)jpeg_height);
    exram_free(image_buf);
    if (ret != 0) {
        LOGE("Display write failed: %d", ret);
        return -1;
    }
    LOGI("Image displayed successfully!");

    LOGI("==============================================");
    LOGI("  Demo completed. Image should be visible.");
    LOGI("==============================================\n");

    /* 保持显示 */
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }

    return 0;
}
