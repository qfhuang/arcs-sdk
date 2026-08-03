/*
 * Copyright (c) 2025, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "webrtc_cam"
#include <lisa_log.h>

#include "camera.h"

#include <stdint.h>
#include <string.h>

#include "IOMuxManager.h"
#include "lisa_camera.h"
#include "lisa_device.h"
#include "lisa_gpio.h"
#include "lisa_jpeg.h"
#include "sysheap.h"

#define CAMERA_DEVICE "camera"
#define DVP_DEVICE "dvp0"
#define CAMERA_DMA_CHANNEL 2U
#define CAMERA_WIDTH 320U
#define CAMERA_HEIGHT 240U
#define GC032A_PAGE_SELECT_REG 0xfeU
#define GC032A_PAGE0 0x00U
#define GC032A_OUTPUT_ORDER_REG 0x49U
#define GC032A_OUTPUT_ORDER_MASK 0x20U

#ifdef CONFIG_BOARD_ARCS_EVB
#define CAM_PWDN_PIN 7U
#define CAM_HSYNC_PIN 10U
#define CAM_VSYNC_PIN 11U
#define CAM_PCLK_PIN 12U
#define CAM_MCLK_PIN 26U
#define CAM_D0_PIN 13U
#define CAM_D1_PIN 14U
#define CAM_D2_PIN 15U
#define CAM_D3_PIN 16U
#define CAM_D4_PIN 17U
#define CAM_D5_PIN 18U
#define CAM_D6_PIN 19U
#define CAM_D7_PIN 20U

void lisa_gpiob_pinmux(void)
{
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_B, CAM_PWDN_PIN,
                              CSK_IOMUX_FUNC_DEFAULT);
}

void lisa_i2c0_pinmux(void)
{
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, 22, 8);
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, 23, 8);
}

void lisa_dvp_pinmux(void)
{
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, CAM_HSYNC_PIN, CSK_IOMUX_FUNC_ALTER16);
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, CAM_VSYNC_PIN, CSK_IOMUX_FUNC_ALTER16);
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, CAM_PCLK_PIN, CSK_IOMUX_FUNC_ALTER16);
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, CAM_D0_PIN, CSK_IOMUX_FUNC_ALTER16);
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, CAM_D1_PIN, CSK_IOMUX_FUNC_ALTER16);
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, CAM_D2_PIN, CSK_IOMUX_FUNC_ALTER16);
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, CAM_D3_PIN, CSK_IOMUX_FUNC_ALTER16);
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, CAM_D4_PIN, CSK_IOMUX_FUNC_ALTER16);
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, CAM_D5_PIN, CSK_IOMUX_FUNC_ALTER16);
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, CAM_D6_PIN, CSK_IOMUX_FUNC_ALTER16);
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, CAM_D7_PIN, CSK_IOMUX_FUNC_ALTER16);
}
#endif

static lisa_device_t *camera_dev;
static lisa_jpeg_encoder_t jpeg_encoder;
static uint8_t *jpeg_output;

int webrtc_camera_init(void)
{
#ifndef CONFIG_BOARD_ARCS_EVB
    LOGE("This sample only supports arcs_evb");
    return -1;
#else
    lisa_device_t *gpioa;
    lisa_device_t *i2c;
    lisa_camera_config_t camera_config;
    lisa_camera_bus_config_t bus_config;
    lisa_jpeg_encoder_cfg_t jpeg_config;
    uint16_t width = 0U;
    uint16_t height = 0U;
    int ret;

    camera_dev = lisa_device_get(CAMERA_DEVICE);
    gpioa = lisa_device_get("gpioa");
    i2c = lisa_device_get("i2c0");
    if (!lisa_device_ready(camera_dev) || !lisa_device_ready(gpioa) ||
        !lisa_device_ready(i2c)) {
        LOGE("Camera dependency is not ready");
        return -1;
    }

    ret = lisa_gpio_configure(gpioa, 23, LISA_GPIO_CONFIG_OUTPUT_HIGH);
    if (ret != LISA_DEVICE_OK) {
        LOGE("Camera power GPIO failed: %d", ret);
        return ret;
    }

    memset(&camera_config, 0, sizeof(camera_config));
    camera_config.hw_config.mclk_pad = CSK_IOMUX_PAD_A;
    camera_config.hw_config.mclk_pin = CAM_MCLK_PIN;
    camera_config.hw_config.pwdn_gpio_dev = lisa_device_get("gpiob");
    camera_config.hw_config.pwdn_pin = CAM_PWDN_PIN;
    camera_config.hw_config.i2c_dev = i2c;
    camera_config.xclk_freq_hz = 12000000U;
    camera_config.fb_count = 3U;

    ret = lisa_camera_setup(camera_dev, &camera_config);
    if (ret != LISA_DEVICE_OK) {
        LOGE("Camera setup failed: %d", ret);
        return ret;
    }

    ret = lisa_camera_set_pixformat(camera_dev, LISA_CAMERA_PIXFMT_YUV422);
    if (ret != LISA_DEVICE_OK) {
        LOGE("Set YUV422 failed: %d", ret);
        return ret;
    }

    ret = lisa_camera_set_reg(camera_dev, GC032A_PAGE_SELECT_REG, 0xffU,
                              GC032A_PAGE0);
    if (ret != LISA_DEVICE_OK) {
        LOGE("Select GC032A page 0 failed: %d", ret);
        return ret;
    }
    ret = lisa_camera_set_reg(camera_dev, GC032A_OUTPUT_ORDER_REG,
                              GC032A_OUTPUT_ORDER_MASK, 0U);
    if (ret != LISA_DEVICE_OK) {
        LOGE("Set GC032A YUV byte order failed: %d", ret);
        return ret;
    }
    ret = lisa_camera_get_reg(camera_dev, GC032A_OUTPUT_ORDER_REG,
                              GC032A_OUTPUT_ORDER_MASK);
    if (ret != 0) {
        LOGE("Verify GC032A YUV byte order failed: 0x%x", ret);
        return ret < 0 ? ret : -1;
    }
    LOGI("GC032A YUV byte order: little endian");

    ret = lisa_camera_get_framesize(camera_dev, &width, &height);
    if (ret != LISA_DEVICE_OK || width != CAMERA_WIDTH || height != CAMERA_HEIGHT) {
        LOGE("Expected QVGA camera, got %ux%u (ret=%d)", width, height, ret);
        return -1;
    }

    memset(&bus_config, 0, sizeof(bus_config));
    bus_config.dma_channel = CAMERA_DMA_CHANNEL;
    bus_config.bus_type = LISA_CAMERA_BUS_DVP;
    bus_config.width = width;
    bus_config.height = height;
    bus_config.pixel_format = LISA_CAMERA_PIXFMT_YUV422;
    bus_config.config.dvp.dvp_dev = lisa_device_get(DVP_DEVICE);
    bus_config.config.dvp.dvp_freq = camera_config.xclk_freq_hz;
    bus_config.config.dvp.data_align = 1U;
    bus_config.config.dvp.pclk_polarity = 0U;
    bus_config.config.dvp.vsync_polarity = 1U;
    bus_config.config.dvp.hsync_polarity = 1U;

    ret = lisa_camera_attach_bus(camera_dev, &bus_config);
    if (ret != LISA_DEVICE_OK) {
        LOGE("Attach DVP failed: %d", ret);
        return ret;
    }

    jpeg_output = (uint8_t *)exram_malloc(32U, CONFIG_WEBRTC_VIDEO_MAX_FRAME_SIZE);
    if (jpeg_output == NULL) {
        LOGE("Cannot allocate %u-byte JPEG buffer", CONFIG_WEBRTC_VIDEO_MAX_FRAME_SIZE);
        return -1;
    }

    memset(&jpeg_encoder, 0, sizeof(jpeg_encoder));
    memset(&jpeg_config, 0, sizeof(jpeg_config));
    jpeg_config.width = width;
    jpeg_config.height = height;
    jpeg_config.input_format = LISA_JPEG_PIXEL_FORMAT_YUV422;
    jpeg_encoder.in_ch = dma_2d_ch6;
    jpeg_encoder.transfer_ch = dma_2d_ch7;
    jpeg_encoder.out_ch = dma_2d_ch8;
    ret = lisa_jpeg_encoder_init(&jpeg_encoder, &jpeg_config);
    if (ret != 0) {
        LOGE("JPEG encoder init failed: %d", ret);
        exram_free(jpeg_output);
        jpeg_output = NULL;
        return ret;
    }

    ret = lisa_camera_start(camera_dev);
    if (ret != LISA_DEVICE_OK) {
        LOGE("Camera start failed: %d", ret);
        return ret;
    }

    LOGI("Camera ready: QVGA YUV422, hardware JPEG");
    return 0;
#endif
}

int webrtc_camera_capture_jpeg(const uint8_t **data, uint32_t *size)
{
    lisa_camera_fb_t *fb = NULL;
    uint32_t output_size = CONFIG_WEBRTC_VIDEO_MAX_FRAME_SIZE;
    int ret;

    if (data == NULL || size == NULL || camera_dev == NULL || jpeg_output == NULL) {
        return -1;
    }

    ret = lisa_camera_capture(camera_dev, &fb);
    if (ret != LISA_DEVICE_OK || fb == NULL) {
        return -1;
    }

    ret = lisa_jpeg_encode(&jpeg_encoder, fb->buf, jpeg_output, &output_size);
    (void)lisa_camera_release_fb(camera_dev, fb);
    if (ret != 0 || output_size > CONFIG_WEBRTC_VIDEO_MAX_FRAME_SIZE) {
        LOGW("JPEG encode failed or oversized: ret=%d size=%u", ret, output_size);
        return -1;
    }

    *data = jpeg_output;
    *size = output_size;
    return 0;
}
