/*
 * Copyright (c) 2025, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <string.h>
#include "lisa_device.h"
#include "lisa_display_bus.h"
#include "lisa_display_panel.h"
#include "lisa_gpio.h"
#include "lisa_mem.h"
#include "mipi_dcs.h"

#define LOG_TAG "panel.gh_interp"
#include "lisa_log.h"

#define GH_INTERP_CMD_BITS 32
#define GH_INTERP_QSPI_WRITE_CMD(cmd) ((((cmd) & 0xFFU) << 8) | (LCD_OPCODE_WRITE_CMD << 24))
#define GH_INTERP_PIXEL_FORMAT 0x55U

static const uint8_t gh_interp_vsync_marker[] = { 0xde, 0x00, 0x61, 0x00 };
static const uint8_t gh_interp_hsync_marker[] = { 0xde, 0x00, 0x60, 0x00 };

struct panel_gh_interp_priv {
    lisa_display_orientation_t orientation;
};

static const lisa_display_bus_api_t *gh_interp_get_bus_api(lisa_display_panel_t *panel)
{
    if (!panel || !panel->bus_dev || !panel->bus_dev->api) {
        return NULL;
    }

    return (const lisa_display_bus_api_t *)panel->bus_dev->api;
}

static int gh_interp_send_marker_transaction(lisa_display_panel_t *panel, const uint8_t *marker, size_t marker_len)
{
    const lisa_display_bus_api_t *bus_api = gh_interp_get_bus_api(panel);
    int ret;

    if (!bus_api || !bus_api->trans_cmd_data || !bus_api->transfer_control) {
        return LISA_DEVICE_ERR_NOT_SUPPORT;
    }

    bus_api->transfer_control(panel->bus_dev, true);
    ret = bus_api->trans_cmd_data(panel->bus_dev, 0, 0, marker, marker_len);
    bus_api->transfer_control(panel->bus_dev, false);

    return ret;
}

static int gh_interp_send_line(lisa_display_panel_t *panel, const uint16_t *line_pixels, size_t line_bytes)
{
    const lisa_display_bus_api_t *bus_api = gh_interp_get_bus_api(panel);
    int ret;

    if (!bus_api || !bus_api->trans_cmd_data || !bus_api->write_pixels
        || !bus_api->wait_for_completion || !bus_api->transfer_control) {
        return LISA_DEVICE_ERR_NOT_SUPPORT;
    }

    bus_api->transfer_control(panel->bus_dev, true);

    ret = bus_api->trans_cmd_data(panel->bus_dev, 0, 0, gh_interp_hsync_marker, sizeof(gh_interp_hsync_marker));
    if (ret != LISA_DEVICE_OK) {
        bus_api->transfer_control(panel->bus_dev, false);
        return ret;
    }

    ret = bus_api->write_pixels(panel->bus_dev, line_pixels, line_bytes);
    if (ret != LISA_DEVICE_OK) {
        bus_api->transfer_control(panel->bus_dev, false);
        return ret;
    }

    ret = bus_api->wait_for_completion(panel->bus_dev, 1000);
    bus_api->transfer_control(panel->bus_dev, false);

    return ret;
}

static int gh_interp_init(lisa_display_panel_t *panel)
{
    struct panel_gh_interp_priv *priv = lisa_mem_alloc(sizeof(*priv));
    uint8_t pixel_format = GH_INTERP_PIXEL_FORMAT;
    int ret;

    if (!priv) {
        return LISA_DEVICE_ERR_NO_MEM;
    }

    panel->priv_data = priv;
    panel->caps.width = CONFIG_PANEL_GH_INTERP_WIDTH;
    panel->caps.height = CONFIG_PANEL_GH_INTERP_HEIGHT;
    panel->caps.pixel_format = LISA_DISPLAY_PIXEL_FORMAT_RGB_565;
    panel->caps.orientation = LISA_DISPLAY_ORIENTATION_0;
    panel->caps.supported_pixel_formats = (1U << LISA_DISPLAY_PIXEL_FORMAT_RGB_565);
    priv->orientation = LISA_DISPLAY_ORIENTATION_0;

    if (panel->rst_gpio) {
        lisa_gpio_write_pin(panel->rst_gpio, panel->rst_pin, 1);
        lisa_thread_mdelay(10);
        lisa_gpio_write_pin(panel->rst_gpio, panel->rst_pin, 0);
        lisa_thread_mdelay(10);
        lisa_gpio_write_pin(panel->rst_gpio, panel->rst_pin, 1);
        lisa_thread_mdelay(10);
    }

    ret = panel_write_cmd_data(panel, GH_INTERP_QSPI_WRITE_CMD(LCD_CMD_COLMOD), GH_INTERP_CMD_BITS,
                               &pixel_format, sizeof(pixel_format));
    if (ret != LISA_DEVICE_OK) {
        LISA_LOGE(LOG_TAG, "Failed to set pixel format: %d", ret);
        return ret;
    }

    LISA_LOGI(LOG_TAG, "GH Interp initialized");
    return LISA_DEVICE_OK;
}

static int gh_interp_get_capabilities(lisa_display_panel_t *panel, lisa_display_capabilities_t *caps)
{
    if (!caps) {
        return LISA_DEVICE_ERR_INVALID;
    }

    memcpy(caps, &panel->caps, sizeof(*caps));
    return LISA_DEVICE_OK;
}

static int gh_interp_write(lisa_display_panel_t *panel, uint16_t x, uint16_t y,
                           const lisa_display_buffer_desc_t *desc, const void *buf)
{
    const uint16_t *pixels = (const uint16_t *)buf;
    size_t stride_pixels;
    size_t required_size;
    size_t line_bytes;
    int ret;

    if (!panel || !desc || !buf) {
        return LISA_DEVICE_ERR_INVALID;
    }

    if (panel->caps.orientation != LISA_DISPLAY_ORIENTATION_0) {
        return LISA_DEVICE_ERR_NOT_SUPPORT;
    }

    if (x != 0 || y != 0 || desc->width != panel->caps.width || desc->height != panel->caps.height) {
        LISA_LOGE(LOG_TAG, "GH Interp only supports full-frame refresh");
        return LISA_DEVICE_ERR_NOT_SUPPORT;
    }

    stride_pixels = desc->pitch ? desc->pitch : desc->width;
    if (stride_pixels < desc->width) {
        return LISA_DEVICE_ERR_INVALID;
    }

    required_size = stride_pixels * desc->height * sizeof(uint16_t);
    if (desc->buf_size && desc->buf_size < required_size) {
        return LISA_DEVICE_ERR_INVALID;
    }

    line_bytes = desc->width * sizeof(uint16_t);

#if CONFIG_DCACHE_ENABLE
    dcache_clean_range((size_t)buf, (size_t)buf + required_size);
#endif

    ret = gh_interp_send_marker_transaction(panel, gh_interp_vsync_marker, sizeof(gh_interp_vsync_marker));
    if (ret != LISA_DEVICE_OK) {
        LISA_LOGE(LOG_TAG, "Failed to send VSYNC marker: %d", ret);
        return ret;
    }

    for (uint16_t row = 0; row < desc->height; row++) {
        const uint16_t *line = pixels + ((size_t)row * stride_pixels);

        ret = gh_interp_send_line(panel, line, line_bytes);
        if (ret != LISA_DEVICE_OK) {
            LISA_LOGE(LOG_TAG, "Failed to send line %u: %d", row, ret);
            return ret;
        }
    }

    return LISA_DEVICE_OK;
}

static int gh_interp_blanking_on(lisa_display_panel_t *panel)
{
    (void)panel;
    return LISA_DEVICE_OK;
}

static int gh_interp_blanking_off(lisa_display_panel_t *panel)
{
    (void)panel;
    return LISA_DEVICE_OK;
}

static int gh_interp_set_brightness(lisa_display_panel_t *panel, uint8_t brightness)
{
    return panel_set_backlight_brightness(&panel->backlight, brightness);
}

static int gh_interp_set_orientation(lisa_display_panel_t *panel, lisa_display_orientation_t orientation)
{
    struct panel_gh_interp_priv *priv = (struct panel_gh_interp_priv *)panel->priv_data;

    if (orientation != LISA_DISPLAY_ORIENTATION_0) {
        return LISA_DEVICE_ERR_NOT_SUPPORT;
    }

    panel->caps.orientation = orientation;
    priv->orientation = orientation;
    return LISA_DEVICE_OK;
}

const lisa_display_panel_driver_t lisa_display_gh_interp_driver = {
    .init = gh_interp_init,
    .get_capabilities = gh_interp_get_capabilities,
    .write = gh_interp_write,
    .blanking_on = gh_interp_blanking_on,
    .blanking_off = gh_interp_blanking_off,
    .set_brightness = gh_interp_set_brightness,
    .set_orientation = gh_interp_set_orientation,
};

static int panel_gh_interp_device_init(void)
{
    LISA_LOGD(LOG_TAG, "GH Interp device registered");
    return LISA_DEVICE_OK;
}

LISA_DEVICE_REGISTER(lcd_panel, &lisa_display_gh_interp_driver, NULL, NULL, &panel_gh_interp_device_init,
                     LISA_DEVICE_LEVEL_NORMAL, LISA_DEVICE_PRIORITY_HIGH);
