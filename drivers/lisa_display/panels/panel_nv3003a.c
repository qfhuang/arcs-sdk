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

#define LOG_TAG "panel.nv3003a"
#include "lisa_log.h"

#define NV3003A_QSPI_CMD_BITS 32
#define NV3003A_QSPI_CMD(cmd) (((uint32_t)(cmd) & 0xffU) << 8 | ((uint32_t)LCD_OPCODE_WRITE_CMD << 24))
#define NV3003A_QSPI_IMG(cmd) (((uint32_t)(cmd) & 0xffU) << 8 | ((uint32_t)LCD_OPCODE_WRITE_IMG << 24))
#define NV3003A_CMD_DEEP_STANDBY 0x4f

struct panel_nv3003a_priv {
    lisa_display_orientation_t orientation;
};

/* HE311-015T2BZZ 1.5-inch 360x360 NV3003A vendor initialization sequence. */
static const uint8_t nv3003a_init_sequence[] = {
    0xff, 1, 0xa5,
    0x40, 1, 0x04,
    0x55, 3, 0x03, 0x00, 0xb4,
    0x56, 4, 0x03, 0x09, 0x66, 0x46,
    0x57, 1, 0x08,
    0x82, 1, 0x05,
    0x83, 1, 0x7d,
    0x84, 1, 0x91,
    0x85, 1, 0x4E,
    0x8a, 1, 0x3f,
    0x8b, 1, 0x80,
    0x8f, 2, 0x33, 0x03,
    0x9a, 1, 0x08,
    0x9b, 1, 0x08,
    0x9d, 1, 0x04,
    0x9e, 1, 0xc6,
    0xA8, 2, 0x00, 0x03,
    0xA9, 2, 0x00, 0x07,
    0xae, 2, 0x02, 0xd8,
    0xaf, 2, 0x02, 0xdc,
    0xb0, 1, 0xfd,
    0xAA, 1, 0xff,
    0xb3, 1, 0x03,
    0xb4, 2, 0x00, 0x04,
    0xb5, 2, 0x02, 0xe0,
    0xb6, 1, 0xfd,
    0xb7, 1, 0xff,
    0xb9, 1, 0x14,
    0xba, 1, 0x03,
    0xa2, 2, 0x20, 0x2a,
    0xa4, 2, 0x2a, 0x20,
    0xa6, 2, 0x20, 0xa6,
    0xa7, 2, 0x99, 0x92,
    0xCF, 1, 0x2D,
    0xD0, 1, 0x2D,
    0xD1, 1, 0x2d,
    0xD2, 1, 0x2d,
    0xD5, 3, 0x00, 0xec, 0xae,
    0xd6, 2, 0xb4, 0x78,
    0xD7, 3, 0x11, 0xfd, 0xbe,
    0xD8, 2, 0xb5, 0x78,
    0xD9, 3, 0x46, 0x33, 0x46,
    0xa0, 1, 0xf2,
    0xE1, 1, 0x05,
    0xE2, 2, 0x30, 0x34,
    0xE3, 2, 0x01, 0x54,
    0xE4, 4, 0x21, 0x02, 0x24, 0x29,
    0xE5, 2, 0x01, 0x10,
    0xE6, 2, 0x00, 0x00,
    0xE7, 2, 0x04, 0x2c,
    0xE8, 4, 0x44, 0x45, 0x1D, 0x00,
    0xE9, 1, 0x61,
    0xEA, 2, 0x2F, 0x2b,
    0xEB, 3, 0x00, 0x00, 0x16,
    0xEC, 2, 0x15, 0x41,
    0xED, 2, 0x42, 0x14,
    0xEE, 1, 0x00,
    0xEF, 2, 0x17, 0x1b,
    0xF0, 4, 0x1d, 0x2A, 0x24, 0x1D,
    0xF1, 1, 0x1C,
    0xF2, 2, 0x00, 0x00,
    0xF6, 4, 0x15, 0x64, 0x3B, 0x2D,
    0x60, 1, 0x00,
    0x70, 1, 0x00,
    0x61, 1, 0x0c,
    0x71, 1, 0x0A,
    0x62, 1, 0x12,
    0x72, 1, 0x12,
    0x63, 1, 0x0c,
    0x73, 1, 0x0c,
    0x64, 1, 0x0b,
    0x74, 1, 0x0b,
    0x65, 1, 0x06,
    0x75, 1, 0x09,
    0x66, 1, 0x2e,
    0x76, 1, 0x34,
    0x67, 1, 0x33,
    0x77, 1, 0x34,
    0x68, 1, 0x48,
    0x78, 1, 0x48,
    0x69, 1, 0x0b,
    0x79, 1, 0x0b,
    0x6a, 1, 0x0e,
    0x7a, 1, 0x0e,
    0x6b, 1, 0x34,
    0x7b, 1, 0x32,
    0x6c, 1, 0x2d,
    0x7c, 1, 0x2b,
    0x6d, 1, 0x36,
    0x7d, 1, 0x32,
    0x6e, 1, 0x0f,
    0x7e, 1, 0x0f,
    0xF2, 1, 0x2e,
    0xF9, 2, 0x52, 0x9d,
    0x80, 1, 0x01,
    0x46, 1, 0x10,
    0xFf, 1, 0x00,
    0x3A, 1, 0x55,
    0x35, 1, 0x00,
    0x11, 0,
    0x29, 0,
};

static int nv3003a_send_init_sequence(lisa_display_panel_t *panel)
{
    const uint8_t *seq = (const uint8_t *)panel->init_params;
    size_t seq_len = panel->init_params_len;
    if (!seq || seq_len == 0) {
        seq = nv3003a_init_sequence;
        seq_len = sizeof(nv3003a_init_sequence);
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

        int ret = panel_write_cmd_data(panel, NV3003A_QSPI_CMD(cmd), NV3003A_QSPI_CMD_BITS, p, len);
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

static void nv3003a_hw_reset(lisa_display_panel_t *panel)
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

static int nv3003a_init(lisa_display_panel_t *panel)
{
    struct panel_nv3003a_priv *priv = lisa_mem_alloc(sizeof(*priv));
    if (!priv) {
        return LISA_DEVICE_ERR_NO_MEM;
    }

    panel->priv_data = priv;
    panel->caps.width = CONFIG_PANEL_NV3003A_WIDTH;
    panel->caps.height = CONFIG_PANEL_NV3003A_HEIGHT;
    panel->caps.pixel_format = LISA_DISPLAY_PIXEL_FORMAT_RGB_565;
    panel->caps.orientation = LISA_DISPLAY_ORIENTATION_0;
    panel->caps.supported_pixel_formats = (1U << LISA_DISPLAY_PIXEL_FORMAT_RGB_565);
    priv->orientation = LISA_DISPLAY_ORIENTATION_0;

    if (panel->rst_gpio) {
        nv3003a_hw_reset(panel);
    } else {
        int ret = panel_write_cmd_data(panel, NV3003A_QSPI_CMD(MIPI_DCS_SOFT_RESET),
                                       NV3003A_QSPI_CMD_BITS, NULL, 0);
        if (ret != LISA_DEVICE_OK) {
            lisa_mem_free(priv);
            panel->priv_data = NULL;
            return ret;
        }
        lisa_thread_mdelay(120);
    }

    int ret = nv3003a_send_init_sequence(panel);
    if (ret != LISA_DEVICE_OK) {
        lisa_mem_free(priv);
        panel->priv_data = NULL;
        return ret;
    }

    LISA_LOGI(LOG_TAG, "NV3003A initialized");
    return LISA_DEVICE_OK;
}

static int nv3003a_set_window(lisa_display_panel_t *panel, uint16_t x, uint16_t y,
                              uint16_t w, uint16_t h)
{
    lisa_mem_coord_t x_coord, y_coord;
    lisa_display_panel_mem_area_t area = {
        .panel_w = panel->caps.width,
        .panel_h = panel->caps.height,
        .x_offset = CONFIG_PANEL_NV3003A_X_OFFSET,
        .y_offset = CONFIG_PANEL_NV3003A_Y_OFFSET,
        .x = x,
        .y = y,
        .w = w,
        .h = h,
    };

    panel_set_mem_area(panel, &area, x_coord, y_coord);
    int ret = panel_write_cmd_data(panel, NV3003A_QSPI_CMD(LCD_CMD_CASET), NV3003A_QSPI_CMD_BITS,
                                   x_coord, sizeof(x_coord));
    if (ret != LISA_DEVICE_OK) {
        return ret;
    }

    return panel_write_cmd_data(panel, NV3003A_QSPI_CMD(LCD_CMD_RASET), NV3003A_QSPI_CMD_BITS,
                                y_coord, sizeof(y_coord));
}

static int nv3003a_get_capabilities(lisa_display_panel_t *panel, lisa_display_capabilities_t *caps)
{
    if (!caps) {
        return LISA_DEVICE_ERR_INVALID;
    }

    memcpy(caps, &panel->caps, sizeof(*caps));
    return LISA_DEVICE_OK;
}

static int nv3003a_write(lisa_display_panel_t *panel, uint16_t x, uint16_t y,
                         const lisa_display_buffer_desc_t *desc, const void *buf)
{
    if (!desc || !buf) {
        return LISA_DEVICE_ERR_INVALID;
    }

    int ret = nv3003a_set_window(panel, x, y, desc->width, desc->height);
    if (ret != LISA_DEVICE_OK) {
        return ret;
    }

    return panel_draw_pixels(panel, NV3003A_QSPI_IMG(LCD_CMD_RAMWR), NV3003A_QSPI_CMD_BITS,
                             x, y, desc->width, desc->height, buf);
}

static int nv3003a_blanking_on(lisa_display_panel_t *panel)
{
    return panel_write_cmd_data(panel, NV3003A_QSPI_CMD(LCD_CMD_DISPLAY_OFF),
                                NV3003A_QSPI_CMD_BITS, NULL, 0);
}

static int nv3003a_blanking_off(lisa_display_panel_t *panel)
{
    return panel_write_cmd_data(panel, NV3003A_QSPI_CMD(LCD_CMD_DISPLAY_ON),
                                NV3003A_QSPI_CMD_BITS, NULL, 0);
}

static int nv3003a_set_brightness(lisa_display_panel_t *panel, uint8_t brightness)
{
    return panel_set_backlight_brightness(&panel->backlight, brightness);
}

static int nv3003a_set_orientation(lisa_display_panel_t *panel, lisa_display_orientation_t orientation)
{
    struct panel_nv3003a_priv *priv = (struct panel_nv3003a_priv *)panel->priv_data;

    panel->caps.orientation = orientation;
    if (priv) {
        priv->orientation = orientation;
    }

    return LISA_DEVICE_OK;
}

static int nv3003a_enter_sleep(lisa_display_panel_t *panel)
{
#ifdef CONFIG_PANEL_NV3003A_DEEP_STANDBY
    if (!panel->rst_gpio) {
        LISA_LOGE(LOG_TAG, "Deep standby requires rst_gpio");
        return LISA_DEVICE_ERR_INVALID;
    }
#endif

    int ret = panel_write_cmd_data(panel, NV3003A_QSPI_CMD(LCD_CMD_DISPLAY_OFF),
                                   NV3003A_QSPI_CMD_BITS, NULL, 0);
    if (ret != LISA_DEVICE_OK) {
        return ret;
    }
    lisa_thread_mdelay(5);

    ret = panel_write_cmd_data(panel, NV3003A_QSPI_CMD(LCD_CMD_SLEEP_IN),
                               NV3003A_QSPI_CMD_BITS, NULL, 0);
    if (ret != LISA_DEVICE_OK) {
        return ret;
    }
    lisa_thread_mdelay(120);

#ifdef CONFIG_PANEL_NV3003A_DEEP_STANDBY
    uint8_t dstb = 0x01;
    ret = panel_write_cmd_data(panel, NV3003A_QSPI_CMD(NV3003A_CMD_DEEP_STANDBY),
                               NV3003A_QSPI_CMD_BITS, &dstb, sizeof(dstb));
    if (ret != LISA_DEVICE_OK) {
        return ret;
    }
    lisa_thread_mdelay(120);
#endif

    return LISA_DEVICE_OK;
}

static int nv3003a_exit_sleep(lisa_display_panel_t *panel)
{
#ifdef CONFIG_PANEL_NV3003A_DEEP_STANDBY
    if (!panel->rst_gpio) {
        LISA_LOGE(LOG_TAG, "Deep standby requires rst_gpio");
        return LISA_DEVICE_ERR_INVALID;
    }

    nv3003a_hw_reset(panel);

    int ret = panel_write_cmd_data(panel, NV3003A_QSPI_CMD(LCD_CMD_SLEEP_OUT),
                                   NV3003A_QSPI_CMD_BITS, NULL, 0);
    if (ret != LISA_DEVICE_OK) {
        return ret;
    }
    lisa_thread_mdelay(5);

    ret = panel_write_cmd_data(panel, NV3003A_QSPI_CMD(LCD_CMD_DISPLAY_ON),
                               NV3003A_QSPI_CMD_BITS, NULL, 0);
    if (ret != LISA_DEVICE_OK) {
        return ret;
    }
    lisa_thread_mdelay(5);

    return nv3003a_send_init_sequence(panel);
#else
    int ret = panel_write_cmd_data(panel, NV3003A_QSPI_CMD(LCD_CMD_SLEEP_OUT),
                                   NV3003A_QSPI_CMD_BITS, NULL, 0);
    if (ret != LISA_DEVICE_OK) {
        return ret;
    }
    lisa_thread_mdelay(120);

    ret = panel_write_cmd_data(panel, NV3003A_QSPI_CMD(LCD_CMD_DISPLAY_ON),
                               NV3003A_QSPI_CMD_BITS, NULL, 0);
    if (ret == LISA_DEVICE_OK) {
        lisa_thread_mdelay(10);
    }
    return ret;
#endif
}

const lisa_display_panel_driver_t lisa_display_nv3003a_driver = {
    .init = nv3003a_init,
    .write = nv3003a_write,
    .blanking_on = nv3003a_blanking_on,
    .blanking_off = nv3003a_blanking_off,
    .set_brightness = nv3003a_set_brightness,
    .set_orientation = nv3003a_set_orientation,
    .get_capabilities = nv3003a_get_capabilities,
    .enter_sleep = nv3003a_enter_sleep,
    .exit_sleep = nv3003a_exit_sleep,
};

int panel_nv3003a_device_init(void)
{
    LISA_LOGD(LOG_TAG, "NV3003A device registered");
    return LISA_DEVICE_OK;
}

LISA_DEVICE_REGISTER(nv3003a, &lisa_display_nv3003a_driver, NULL, NULL, &panel_nv3003a_device_init, LISA_DEVICE_LEVEL_NORMAL, LISA_DEVICE_PRIORITY_HIGH);
