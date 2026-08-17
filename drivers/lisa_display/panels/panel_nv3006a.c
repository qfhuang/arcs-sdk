/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <string.h>

#include "lisa_display_panel.h"
#include "lisa_mem.h"
#include "lisa_device.h"
#include "lisa_thread.h"
#include "mipi_dcs.h"
#include "lisa_gpio.h"

#define LOG_TAG "panel.nv3006a"
#include "lisa_log.h"

#define NV3006A_QSPI_CMD_BITS 32
#define NV3006A_QSPI_CMD(cmd) (((uint32_t)(cmd) & 0xffU) << 8 | ((uint32_t)LCD_OPCODE_WRITE_CMD << 24))
#define NV3006A_QSPI_IMG(cmd) (((uint32_t)(cmd) & 0xffU) << 8 | ((uint32_t)LCD_OPCODE_WRITE_IMG << 24))
#define NV3006A_CMD_DEEP_STANDBY 0x4f

struct panel_nv3006a_priv {
    lisa_display_orientation_t orientation;
};

/* FX019BIN227 1.88-inch 240x284 NV3006A vendor initialization sequence. */
static const uint8_t nv3006a_init_sequence[] = {
    0xff, 1, 0xa5,
    0x9a, 1, 0x08,
    0x9b, 1, 0x08,
    0x9c, 1, 0xa0,
    0x9d, 1, 0x04,
    0x9e, 1, 0x46,
    0x84, 1, 0x78,
    0x83, 1, 0x77,
    0x85, 1, 0x27,
    0x8f, 2, 0x22, 0x03,
    0x8b, 1, 0xff,
    0xf6, 2, 0x00, 0x78,
    0x60, 1, 0x00,
    0x70, 1, 0x00,
    0x61, 1, 0x07,
    0x71, 1, 0x07,
    0x62, 1, 0x0d,
    0x72, 1, 0x0d,
    0x6c, 1, 0x2f,
    0x7c, 1, 0x2f,
    0x6d, 1, 0x33,
    0x7d, 1, 0x33,
    0x6e, 1, 0x0f,
    0x7e, 1, 0x0f,
    0x66, 1, 0x34,
    0x76, 1, 0x34,
    0x68, 1, 0x4a,
    0x78, 1, 0x4a,
    0x63, 1, 0x0a,
    0x73, 1, 0x0a,
    0x64, 1, 0x0a,
    0x74, 1, 0x0a,
    0x65, 1, 0x05,
    0x75, 1, 0x05,
    0x67, 1, 0x34,
    0x77, 1, 0x34,
    0x69, 1, 0x08,
    0x79, 1, 0x08,
    0x6a, 1, 0x11,
    0x7a, 1, 0x11,
    0x6b, 1, 0x11,
    0x7b, 1, 0x11,
    0x6f, 1, 0x00,
    0x7f, 1, 0x00,
    0x52, 1, 0x8e,
    0x53, 1, 0x13,
    0x54, 1, 0x13,
    0x55, 1, 0x2d,
    0x56, 1, 0x2d,
    0xa0, 3, 0x28, 0x68, 0x00,
    0xa1, 1, 0x88,
    0xa2, 1, 0x87,
    0xa9, 1, 0x00,
    0xAB, 2, 0x00, 0x1d,
    0xAC, 2, 0x02, 0x64,
    0xAD, 2, 0x03, 0xff,
    0xAE, 2, 0x03, 0xff,
    0xb6, 1, 0x02,
    0xb7, 1, 0x00,
    0xb8, 1, 0x00,
    0xBB, 1, 0x87,
    0xBC, 1, 0x86,
    0xB9, 1, 0x85,
    0xBA, 1, 0x84,
    0xBF, 1, 0x83,
    0xC0, 1, 0x82,
    0xBD, 1, 0x81,
    0xBE, 1, 0x00,
    0xC8, 2, 0x22, 0x22,
    0xCB, 1, 0x5c,
    0xCC, 1, 0x5d,
    0xC9, 1, 0x5e,
    0xCA, 1, 0x5f,
    0xCD, 2, 0x22, 0x22,
    0xD0, 1, 0x60,
    0xD1, 1, 0x61,
    0xCE, 1, 0x62,
    0xCF, 1, 0x63,
    0xc5, 1, 0x00,
    0xc6, 1, 0xaf,
    0xc7, 1, 0x01,
    0xd2, 1, 0x8b,
    0xd3, 2, 0x02, 0x64,
    0xd7, 2, 0x02, 0x01,
    0xe0, 1, 0x00,
    0xe1, 2, 0x03, 0x0a,
    0xe2, 1, 0x04,
    0xe3, 1, 0x01,
    0xe4, 1, 0x0e,
    0xe5, 1, 0x01,
    0xe6, 1, 0x19,
    0xe7, 1, 0x10,
    0xe8, 1, 0x10,
    0xe9, 1, 0x21,
    0xea, 1, 0x12,
    0xeb, 1, 0xea,
    0xec, 1, 0x04,
    0xed, 1, 0x07,
    0xee, 1, 0x17,
    0xef, 1, 0x19,
    0xf0, 1, 0xea,
    0xf1, 1, 0x0e,
    0xf2, 4, 0x2e, 0x1b, 0x0b, 0x20,
    0xf9, 1, 0x57,
    0x35, 1, 0x00,
    0x44, 2, 0x00, 0x10,
    0x46, 1, 0x10,
    0x57, 1, 0x15,
    0xff, 1, 0x00,
    0x36, 1, 0x00,
    0x3a, 1, 0x55,
    0x11, 0,
    0x29, 0,
};

static int nv3006a_send_init_sequence(lisa_display_panel_t *panel)
{
    const uint8_t *seq = (const uint8_t *)panel->init_params;
    size_t seq_len = panel->init_params_len;
    if (!seq || seq_len == 0) {
        seq = nv3006a_init_sequence;
        seq_len = sizeof(nv3006a_init_sequence);
    }

    const uint8_t *p = seq;
    const uint8_t *end = seq + seq_len;
    while (p + 2 <= end) {
        uint8_t cmd = *p++;
        uint8_t len = *p++;
        if (p + len > end) {
            LISA_LOGW(LOG_TAG, "Init sequence truncated for cmd 0x%02x", cmd);
            return LISA_DEVICE_ERR_INVALID;
        }

        int ret = panel_write_cmd_data(panel, NV3006A_QSPI_CMD(cmd), NV3006A_QSPI_CMD_BITS, p, len);
        if (ret != LISA_DEVICE_OK) {
            return ret;
        }

        if (cmd == LCD_CMD_SLEEP_OUT) {
            lisa_thread_mdelay(120);
        } else if (cmd == LCD_CMD_DISPLAY_ON) {
            lisa_thread_mdelay(20);
        }
        p += len;
    }

    if (p != end) {
        LISA_LOGW(LOG_TAG, "Init sequence has trailing byte");
        return LISA_DEVICE_ERR_INVALID;
    }

    return LISA_DEVICE_OK;
}

static void nv3006a_hw_reset(lisa_display_panel_t *panel)
{
    if (!panel->rst_gpio) {
        return;
    }

    lisa_gpio_write_pin(panel->rst_gpio, panel->rst_pin, 1);
    lisa_thread_mdelay(10);
    lisa_gpio_write_pin(panel->rst_gpio, panel->rst_pin, 0);
    lisa_thread_mdelay(10);
    lisa_gpio_write_pin(panel->rst_gpio, panel->rst_pin, 1);
    lisa_thread_mdelay(100);
}

static int nv3006a_init(lisa_display_panel_t *panel)
{
    struct panel_nv3006a_priv *priv = lisa_mem_alloc(sizeof(*priv));
    if (!priv) {
        return LISA_DEVICE_ERR_NO_MEM;
    }

    panel->priv_data = priv;
    panel->caps.width = CONFIG_PANEL_NV3006A_WIDTH;
    panel->caps.height = CONFIG_PANEL_NV3006A_HEIGHT;
    panel->caps.pixel_format = LISA_DISPLAY_PIXEL_FORMAT_RGB_565;
    panel->caps.orientation = LISA_DISPLAY_ORIENTATION_0;
    panel->caps.supported_pixel_formats = (1U << LISA_DISPLAY_PIXEL_FORMAT_RGB_565);
    priv->orientation = LISA_DISPLAY_ORIENTATION_0;

    if (panel->rst_gpio) {
        nv3006a_hw_reset(panel);
    } else {
        int ret = panel_write_cmd_data(panel, NV3006A_QSPI_CMD(MIPI_DCS_SOFT_RESET),
                                       NV3006A_QSPI_CMD_BITS, NULL, 0);
        if (ret != LISA_DEVICE_OK) {
            lisa_mem_free(priv);
            panel->priv_data = NULL;
            return ret;
        }
        lisa_thread_mdelay(120);
    }

    int ret = nv3006a_send_init_sequence(panel);
    if (ret != LISA_DEVICE_OK) {
        lisa_mem_free(priv);
        panel->priv_data = NULL;
        return ret;
    }

    LISA_LOGI(LOG_TAG, "NV3006A initialized");
    return LISA_DEVICE_OK;
}

static int nv3006a_set_window(lisa_display_panel_t *panel, uint16_t x, uint16_t y,
                              uint16_t w, uint16_t h)
{
    lisa_mem_coord_t x_coord, y_coord;
    lisa_display_panel_mem_area_t area = {
        .panel_w = panel->caps.width,
        .panel_h = panel->caps.height,
        .x_offset = CONFIG_PANEL_NV3006A_X_OFFSET,
        .y_offset = CONFIG_PANEL_NV3006A_Y_OFFSET,
        .x = x,
        .y = y,
        .w = w,
        .h = h,
    };

    panel_set_mem_area(panel, &area, x_coord, y_coord);
    int ret = panel_write_cmd_data(panel, NV3006A_QSPI_CMD(LCD_CMD_CASET), NV3006A_QSPI_CMD_BITS,
                                   x_coord, sizeof(x_coord));
    if (ret != LISA_DEVICE_OK) {
        return ret;
    }

    return panel_write_cmd_data(panel, NV3006A_QSPI_CMD(LCD_CMD_RASET), NV3006A_QSPI_CMD_BITS,
                                y_coord, sizeof(y_coord));
}

static int nv3006a_get_capabilities(lisa_display_panel_t *panel, lisa_display_capabilities_t *caps)
{
    if (!caps) {
        return LISA_DEVICE_ERR_INVALID;
    }

    memcpy(caps, &panel->caps, sizeof(*caps));
    return LISA_DEVICE_OK;
}

static int nv3006a_write(lisa_display_panel_t *panel, uint16_t x, uint16_t y,
                         const lisa_display_buffer_desc_t *desc, const void *buf)
{
    if (!desc || !buf) {
        return LISA_DEVICE_ERR_INVALID;
    }

    int ret = nv3006a_set_window(panel, x, y, desc->width, desc->height);
    if (ret != LISA_DEVICE_OK) {
        return ret;
    }

    return panel_draw_pixels(panel, NV3006A_QSPI_IMG(LCD_CMD_RAMWR), NV3006A_QSPI_CMD_BITS,
                             x, y, desc->width, desc->height, buf);
}

static int nv3006a_blanking_on(lisa_display_panel_t *panel)
{
    return panel_write_cmd_data(panel, NV3006A_QSPI_CMD(LCD_CMD_DISPLAY_OFF),
                                NV3006A_QSPI_CMD_BITS, NULL, 0);
}

static int nv3006a_blanking_off(lisa_display_panel_t *panel)
{
    return panel_write_cmd_data(panel, NV3006A_QSPI_CMD(LCD_CMD_DISPLAY_ON),
                                NV3006A_QSPI_CMD_BITS, NULL, 0);
}

static int nv3006a_set_brightness(lisa_display_panel_t *panel, uint8_t brightness)
{
    return panel_set_backlight_brightness(&panel->backlight, brightness);
}

static int nv3006a_set_orientation(lisa_display_panel_t *panel, lisa_display_orientation_t orientation)
{
    struct panel_nv3006a_priv *priv = (struct panel_nv3006a_priv *)panel->priv_data;

    panel->caps.orientation = orientation;
    if (priv) {
        priv->orientation = orientation;
    }

    return LISA_DEVICE_OK;
}

static int nv3006a_enter_sleep(lisa_display_panel_t *panel)
{
#ifdef CONFIG_PANEL_NV3006A_DEEP_STANDBY
    if (!panel->rst_gpio) {
        LISA_LOGE(LOG_TAG, "Deep standby requires rst_gpio");
        return LISA_DEVICE_ERR_INVALID;
    }
#endif

    int ret = panel_write_cmd_data(panel, NV3006A_QSPI_CMD(LCD_CMD_DISPLAY_OFF),
                                   NV3006A_QSPI_CMD_BITS, NULL, 0);
    if (ret != LISA_DEVICE_OK) {
        return ret;
    }
    lisa_thread_mdelay(5);

    ret = panel_write_cmd_data(panel, NV3006A_QSPI_CMD(LCD_CMD_SLEEP_IN),
                               NV3006A_QSPI_CMD_BITS, NULL, 0);
    if (ret != LISA_DEVICE_OK) {
        return ret;
    }
    lisa_thread_mdelay(120);

#ifdef CONFIG_PANEL_NV3006A_DEEP_STANDBY
    uint8_t dstb = 0x01;
    ret = panel_write_cmd_data(panel, NV3006A_QSPI_CMD(NV3006A_CMD_DEEP_STANDBY),
                               NV3006A_QSPI_CMD_BITS, &dstb, sizeof(dstb));
    if (ret != LISA_DEVICE_OK) {
        return ret;
    }
    lisa_thread_mdelay(120);
#endif

    return LISA_DEVICE_OK;
}

static int nv3006a_exit_sleep(lisa_display_panel_t *panel)
{
#ifdef CONFIG_PANEL_NV3006A_DEEP_STANDBY
    if (!panel->rst_gpio) {
        LISA_LOGE(LOG_TAG, "Deep standby requires rst_gpio");
        return LISA_DEVICE_ERR_INVALID;
    }

    nv3006a_hw_reset(panel);

    int ret = panel_write_cmd_data(panel, NV3006A_QSPI_CMD(LCD_CMD_SLEEP_OUT),
                                   NV3006A_QSPI_CMD_BITS, NULL, 0);
    if (ret != LISA_DEVICE_OK) {
        return ret;
    }
    lisa_thread_mdelay(5);

    ret = panel_write_cmd_data(panel, NV3006A_QSPI_CMD(LCD_CMD_DISPLAY_ON),
                               NV3006A_QSPI_CMD_BITS, NULL, 0);
    if (ret != LISA_DEVICE_OK) {
        return ret;
    }
    lisa_thread_mdelay(5);

    return nv3006a_send_init_sequence(panel);
#else
    int ret = panel_write_cmd_data(panel, NV3006A_QSPI_CMD(LCD_CMD_SLEEP_OUT),
                                   NV3006A_QSPI_CMD_BITS, NULL, 0);
    if (ret != LISA_DEVICE_OK) {
        return ret;
    }
    lisa_thread_mdelay(120);

    ret = panel_write_cmd_data(panel, NV3006A_QSPI_CMD(LCD_CMD_DISPLAY_ON),
                               NV3006A_QSPI_CMD_BITS, NULL, 0);
    if (ret == LISA_DEVICE_OK) {
        lisa_thread_mdelay(10);
    }

    return ret;
#endif
}

const lisa_display_panel_driver_t lisa_display_nv3006a_driver = {
    .init = nv3006a_init,
    .write = nv3006a_write,
    .blanking_on = nv3006a_blanking_on,
    .blanking_off = nv3006a_blanking_off,
    .set_brightness = nv3006a_set_brightness,
    .set_orientation = nv3006a_set_orientation,
    .get_capabilities = nv3006a_get_capabilities,
    .enter_sleep = nv3006a_enter_sleep,
    .exit_sleep = nv3006a_exit_sleep,
};

int panel_nv3006a_device_init(void)
{
    LISA_LOGD(LOG_TAG, "NV3006A device registered");
    return LISA_DEVICE_OK;
}

LISA_DEVICE_REGISTER(nv3006a, &lisa_display_nv3006a_driver, NULL, NULL, &panel_nv3006a_device_init, LISA_DEVICE_LEVEL_NORMAL, LISA_DEVICE_PRIORITY_HIGH);
