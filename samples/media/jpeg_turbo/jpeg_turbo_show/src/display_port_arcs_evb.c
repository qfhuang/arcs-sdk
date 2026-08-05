/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "display_port.h"

#include <stddef.h>
#include <string.h>

#include "FreeRTOS.h"
#include "IOMuxManager.h"
#include "board.h"
#include "heap_private.h"
#include "lisa_device.h"
#include "lisa_display.h"
#include "task.h"

#define LOG_TAG "jpeg_show_arcs"
#include <lisa_log.h>

#define DISPLAY_DEVICE_NAME "display"
#define GPIOA_DEVICE_NAME   "gpioa"
#define GPIOB_DEVICE_NAME   "gpiob"
#define SPI_DEVICE_NAME     "spi1"
#define PWM_DEVICE_NAME     "pwm0"

#define LCD_CS_PIN       5U
#define LCD_SPI_CLK_PIN  3U
#define LCD_SPI_DATA_PIN 1U
#define LCD_SPI_HZ       (50U * 1000U * 1000U)

static lisa_device_t *display_device;
static lisa_display_capabilities_t display_caps;

/* ARCS EVB routes the ST7789P3 reset signal through GPIOA. */
void lisa_gpioa_pinmux(void)
{
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, LCD_RST_PIN, CSK_IOMUX_FUNC_ALTER1);
}

/* ARCS EVB uses GPIOB for the ST7789P3 TE, D/C and chip-select signals. */
void lisa_gpiob_pinmux(void)
{
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_B, LCD_TE_PIN, CSK_IOMUX_FUNC_DEFAULT);
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_B, LCD_CD_PIN, CSK_IOMUX_FUNC_DEFAULT);
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_B, LCD_CS_PIN, CSK_IOMUX_FUNC_DEFAULT);
}

/* ARCS EVB connects the ST7789P3 clock and data signals to SPI1 on PAD_B. */
void lisa_spi1_pinmux(void)
{
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_B, LCD_SPI_CLK_PIN, CSK_IOMUX_FUNC_ALTER6);
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_B, LCD_SPI_DATA_PIN, CSK_IOMUX_FUNC_ALTER6);
}

static int rotate_rgb565_270(const uint8_t *src, uint16_t src_width, uint16_t src_height, uint8_t *dst)
{
    if (!src || !dst) {
        return -1;
    }

    TickType_t start = xTaskGetTickCount();
    for (uint16_t y = 0; y < src_height; y++) {
        for (uint16_t x = 0; x < src_width; x++) {
            size_t src_index = ((size_t)y * src_width + x) * sizeof(uint16_t);
            uint16_t dst_x = y;
            uint16_t dst_y = src_width - 1U - x;
            size_t dst_index = ((size_t)dst_y * src_height + dst_x) * sizeof(uint16_t);

            dst[dst_index] = src[src_index];
            dst[dst_index + 1U] = src[src_index + 1U];
        }
    }
    TickType_t end = xTaskGetTickCount();
    LOGI("Rotated ARCS image 270 degrees: %ux%u -> %ux%u, time=%u ms", src_width, src_height, src_height, src_width,
         (unsigned int)((end - start) * portTICK_PERIOD_MS));
    return 0;
}

int display_port_init(void)
{
    lisa_device_t *gpioa = lisa_device_get(GPIOA_DEVICE_NAME);
    lisa_device_t *gpiob = lisa_device_get(GPIOB_DEVICE_NAME);
    lisa_device_t *spi = lisa_device_get(SPI_DEVICE_NAME);
    lisa_device_t *pwm = lisa_device_get(PWM_DEVICE_NAME);
    lisa_device_t *display = lisa_device_get(DISPLAY_DEVICE_NAME);

    if (!lisa_device_ready(gpioa) || !lisa_device_ready(gpiob) || !lisa_device_ready(spi) || !lisa_device_ready(pwm) ||
        !lisa_device_ready(display)) {
        LOGE("Required ARCS display device is not ready");
        return -1;
    }

    lisa_display_config_t config = {
        .panel_name = "st7789p3",
        .bus_type = LISA_DISPLAY_BUS_SPI_4WIRE,
        .bus_config = {.spi_4wire =
                           {
                               .spi_dev = spi,
                               .cs_gpio = gpiob,
                               .cs_pin = LCD_CS_PIN,
                               .dc_gpio = gpiob,
                               .dc_pin = LCD_CD_PIN,
                               .spi_freq = LCD_SPI_HZ,
                           }},
        .backlight = {.type = LISA_DISPLAY_BACKLIGHT_TYPE_PWM, .config.pwm = {.channel = 0, .dev = pwm, .freq = 2000}},
        .rst_gpio = gpioa,
        .rst_pin = LCD_RST_PIN,
    };

    int ret = lisa_display_attach_bus(display, &config);
    if (ret != LISA_DEVICE_OK) {
        LOGE("Failed to attach ARCS SPI display bus: %d", ret);
        return ret;
    }

    ret = lisa_display_get_capabilities(display, &display_caps);
    if (ret != LISA_DEVICE_OK) {
        LOGE("Failed to get ARCS display capabilities: %d", ret);
        return ret;
    }

    display_device = display;
    LOGI("ARCS ST7789P3 display: %u x %u", display_caps.width, display_caps.height);
    return 0;
}

int display_port_show_rgb565(const uint8_t *pixels, uint16_t width, uint16_t height)
{
    if (!display_device || !pixels) {
        return LISA_DEVICE_ERR_NOT_READY;
    }

    const uint8_t *write_pixels = pixels;
    uint8_t *rotated_pixels = NULL;
    uint16_t write_width = width;
    uint16_t write_height = height;

    /* The sample image is landscape; rotate it for the ARCS 240x320 portrait panel. */
    if (width == 320U && height == 240U) {
        size_t image_size = (size_t)width * height * sizeof(uint16_t);
        rotated_pixels = (uint8_t *)exram_malloc(32, image_size);
        if (!rotated_pixels) {
            LOGE("Failed to allocate ARCS rotation buffer");
            return LISA_DEVICE_ERR_NO_MEM;
        }

        if (rotate_rgb565_270(pixels, width, height, rotated_pixels) != 0) {
            exram_free(rotated_pixels);
            return LISA_DEVICE_ERR_INVALID;
        }
        write_pixels = rotated_pixels;
        write_width = height;
        write_height = width;
    }

    if (write_width > display_caps.width || write_height > display_caps.height) {
        LOGE("Image %ux%u exceeds ARCS display %ux%u", write_width, write_height, display_caps.width,
             display_caps.height);
        exram_free(rotated_pixels);
        return LISA_DEVICE_ERR_INVALID;
    }

    lisa_display_buffer_desc_t desc = {
        .width = write_width,
        .height = write_height,
        .pitch = write_width * sizeof(uint16_t),
        .buf_size = (uint32_t)write_width * write_height * sizeof(uint16_t),
    };

    int ret = lisa_display_write(display_device, 0, 0, &desc, write_pixels);
    if (ret == LISA_DEVICE_OK) {
        ret = lisa_display_blanking_off(display_device);
    }

    exram_free(rotated_pixels);
    return ret;
}
