/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "display_port.h"

#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#include "IOMuxManager.h"
#include "heap_private.h"
#include "lisa_device.h"
#include "lisa_display.h"

#define LOG_TAG "jpeg_show_venusa"
#include <lisa_log.h>

#define DISPLAY_DEVICE_NAME "display"
#define RGB_DEVICE_NAME     "rgb0"
#define GPIOA_DEVICE_NAME   "gpioa"
#define GPIOB_DEVICE_NAME   "gpiob"
#define SW_SPI_DEVICE_NAME  "spi_sw0"

#define ST7701S_RST_PIN 0U

/* VenusA maps the ST7701S software-SPI command channel onto SDIO GPIOB pins. */
#define ST7701S_CMD_SCLK_PIN 10U
#define ST7701S_CMD_MOSI_PIN 11U
#define ST7701S_CMD_CS_PIN   15U
#define ST7701S_CMD_SPI_HZ   62500U

#define LCD_WIDTH         CONFIG_PANEL_ST7701S_WIDTH
#define LCD_HEIGHT        CONFIG_PANEL_ST7701S_HEIGHT
#define RGB_PCLK_HZ       (33U * 1000U * 1000U)
#define RGB_BOUNCE_PIXELS 0U

static lisa_device_t *display_device;
static lisa_display_capabilities_t display_caps;

static int compose_portrait_frame(const uint16_t *source, uint16_t source_width, uint16_t source_height,
                                  uint16_t *frame, uint16_t frame_width, uint16_t frame_height)
{
    if (!source || !frame || !source_width || !source_height) {
        return LISA_DEVICE_ERR_INVALID;
    }

    /*
     * VenusA uses a portrait panel. Rotate the landscape JPEG 270 degrees,
     * then use the largest integer scale that preserves its aspect ratio.
     */
    uint16_t rotated_width = source_height;
    uint16_t rotated_height = source_width;
    uint16_t scale_x = frame_width / rotated_width;
    uint16_t scale_y = frame_height / rotated_height;
    uint16_t scale = scale_x < scale_y ? scale_x : scale_y;
    if (!scale) {
        LOGE("Rotated image %ux%u exceeds VenusA display %ux%u", rotated_width, rotated_height, frame_width,
             frame_height);
        return LISA_DEVICE_ERR_INVALID;
    }

    uint16_t draw_width = rotated_width * scale;
    uint16_t draw_height = rotated_height * scale;
    uint16_t offset_x = (frame_width - draw_width) / 2U;
    uint16_t offset_y = (frame_height - draw_height) / 2U;

    for (uint16_t source_y = 0; source_y < source_height; source_y++) {
        for (uint16_t source_x = 0; source_x < source_width; source_x++) {
            uint16_t pixel = source[(size_t)source_y * source_width + source_x];
            uint16_t rotated_x = source_y;
            uint16_t rotated_y = source_width - 1U - source_x;
            uint16_t target_x = offset_x + rotated_x * scale;
            uint16_t target_y = offset_y + rotated_y * scale;

            for (uint16_t repeat_y = 0; repeat_y < scale; repeat_y++) {
                uint16_t *target = &frame[(size_t)(target_y + repeat_y) * frame_width + target_x];
                for (uint16_t repeat_x = 0; repeat_x < scale; repeat_x++) {
                    target[repeat_x] = pixel;
                }
            }
        }
    }

    LOGI("VenusA image: %ux%u -> rotate 270 -> %ux%u -> scale %ux -> %ux%u at (%u, %u)", source_width,
         source_height, rotated_width, rotated_height, scale, draw_width, draw_height, offset_x, offset_y);
    return LISA_DEVICE_OK;
}

/*
 * VenusA-specific ST7701S setup for the P0397BR009-V5 480x800 RGB panel.
 * Other panels must use their vendor-provided initialization sequence.
 */
// clang-format off
static const uint8_t st7701s_venusa_init_sequence[] = {
    0xFF, 0x05, 0x77, 0x01, 0x00, 0x00, 0x10,
    0xC0, 0x02, 0x63, 0x00,
    0xC1, 0x02, 0x0A, 0x02,
    0xC2, 0x02, 0x31, 0x08,
    0xCC, 0x01, 0x10,
    0xB0, 0x10,
    0x00, 0x11, 0x19, 0x0C, 0x10, 0x06, 0x07, 0x0A,
    0x09, 0x22, 0x04, 0x10, 0x0E, 0x28, 0x30, 0x1C,
    0xB1, 0x10,
    0x00, 0x12, 0x19, 0x0D, 0x10, 0x04, 0x06, 0x07,
    0x08, 0x23, 0x04, 0x12, 0x11, 0x28, 0x30, 0x1C,
    0xFF, 0x05, 0x77, 0x01, 0x00, 0x00, 0x11,
    0xB0, 0x01, 0x4D,
    0xB1, 0x01, 0x3E,
    0xB2, 0x01, 0x07,
    0xB3, 0x01, 0x80,
    0xB5, 0x01, 0x47,
    0xB7, 0x01, 0x85,
    0xB8, 0x01, 0x21,
    0xB9, 0x01, 0x10,
    0xC1, 0x01, 0x78,
    0xC2, 0x01, 0x78,
    0xD0, 0x01, 0x88,
    0xE0, 0x03, 0x00, 0x00, 0x02,
    0xE1, 0x0B,
    0x04, 0x00, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00,
    0x00, 0x20, 0x20,
    0xE2, 0x0D,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00,
    0xE3, 0x04, 0x00, 0x00, 0x33, 0x00,
    0xE4, 0x02, 0x22, 0x00,
    0xE5, 0x10,
    0x04, 0x34, 0xAA, 0xAA, 0x06, 0x34, 0xAA, 0xAA,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0xE6, 0x04, 0x00, 0x00, 0x33, 0x00,
    0xE7, 0x02, 0x22, 0x00,
    0xE8, 0x10,
    0x05, 0x34, 0xAA, 0xAA, 0x07, 0x34, 0xAA, 0xAA,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0xEB, 0x07, 0x02, 0x00, 0x40, 0x40, 0x00, 0x00, 0x00,
    0xEC, 0x02, 0x00, 0x00,
    0xED, 0x10,
    0xFA, 0x45, 0x0B, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xB0, 0x54, 0xAF,
    0xFF, 0x05, 0x77, 0x01, 0x00, 0x00, 0x00,
};
// clang-format on

/* VenusA RGB565 data bus: PCLK/VSYNC/HSYNC/DE and the 16 active color bits. */
void lisa_rgb_pinmux(void)
{
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, 2, CSK_IOMUX_FUNC_ALTER21);  /* PCLK */
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, 20, CSK_IOMUX_FUNC_ALTER21); /* VSYNC */
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, 19, CSK_IOMUX_FUNC_ALTER21); /* HSYNC */
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, 30, CSK_IOMUX_FUNC_ALTER21); /* DE */

    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, 7, CSK_IOMUX_FUNC_ALTER21); /* R3 */
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, 6, CSK_IOMUX_FUNC_ALTER21); /* R4 */
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, 5, CSK_IOMUX_FUNC_ALTER21); /* R5 */
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, 4, CSK_IOMUX_FUNC_ALTER21); /* R6 */
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, 3, CSK_IOMUX_FUNC_ALTER21); /* R7 */

    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, 13, CSK_IOMUX_FUNC_ALTER21); /* G2 */
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, 12, CSK_IOMUX_FUNC_ALTER21); /* G3 */
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, 11, CSK_IOMUX_FUNC_ALTER21); /* G4 */
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, 10, CSK_IOMUX_FUNC_ALTER21); /* G5 */
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, 9, CSK_IOMUX_FUNC_ALTER21);  /* G6 */
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, 8, CSK_IOMUX_FUNC_ALTER21);  /* G7 */

    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, 18, CSK_IOMUX_FUNC_ALTER21); /* B3 */
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, 17, CSK_IOMUX_FUNC_ALTER21); /* B4 */
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, 16, CSK_IOMUX_FUNC_ALTER21); /* B5 */
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, 15, CSK_IOMUX_FUNC_ALTER21); /* B6 */
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, 14, CSK_IOMUX_FUNC_ALTER21); /* B7 */
}

/* VenusA uses PA0 as the ST7701S hardware-reset signal. */
void lisa_gpioa_pinmux(void)
{
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, ST7701S_RST_PIN, CSK_IOMUX_FUNC_ALTER1);
}

/* VenusA repurposes three SDIO pads as GPIOB for the ST7701S command channel. */
void lisa_gpiob_pinmux(void)
{
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_SDIO, 0, CSK_IOMUX_FUNC_ALTER1); /* SDIO_CLK -> GPIOB 10 */
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_SDIO, 1, CSK_IOMUX_FUNC_ALTER1); /* SDIO_CMD -> GPIOB 11 */
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_SDIO, 5, CSK_IOMUX_FUNC_ALTER1); /* SDIO_DAT3 -> GPIOB 15 */
}

int display_port_init(void)
{
    lisa_device_t *display = lisa_device_get(DISPLAY_DEVICE_NAME);
    lisa_device_t *rgb = lisa_device_get(RGB_DEVICE_NAME);
    lisa_device_t *gpioa = lisa_device_get(GPIOA_DEVICE_NAME);
    lisa_device_t *gpiob = lisa_device_get(GPIOB_DEVICE_NAME);
    lisa_device_t *sw_spi = lisa_device_get(SW_SPI_DEVICE_NAME);

    if (!lisa_device_ready(display) || !lisa_device_ready(rgb) || !lisa_device_ready(gpioa) ||
        !lisa_device_ready(gpiob) || !lisa_device_ready(sw_spi)) {
        LOGE("Required VenusA RGB display device is not ready");
        return -1;
    }

    /* These RGB timings are validated for VenusA with the P0397BR009-V5 panel. */
    lisa_display_config_t config = {
        .panel_name = "st7701s",
        .bus_type = LISA_DISPLAY_BUS_RGB,
        .bus_config =
            {
                .rgb =
                    {
                        .rgb_dev = rgb,
                        .pclk_hz = RGB_PCLK_HZ,
                        .bounce_buffer_size = RGB_BOUNCE_PIXELS,
                        .vsync_polarity = LISA_RGB_POLARITY_NEGATIVE,
                        .hsync_polarity = LISA_RGB_POLARITY_NEGATIVE,
                        .pclk_polarity = LISA_RGB_POLARITY_POSITIVE,
                        .de_polarity = LISA_RGB_POLARITY_NEGATIVE,
                        .input_format = LISA_RGB_INPUT_FORMAT_RGB565,
                        .output_format = LISA_RGB_OUTPUT_FORMAT_RGB565,
                        .output_lsb_first = false,
                        .timings =
                            {
                                .h_res = LCD_WIDTH,
                                .v_res = LCD_HEIGHT,
                                .h_pulse_width = 2,
                                .v_pulse_width = 2,
                                .h_front_blanking = 40,
                                .h_back_blanking = 8,
                                .v_front_blanking = 12,
                                .v_back_blanking = 8,
                            },
                    },
            },
        .cmd_bus_type = LISA_DISPLAY_CMD_BUS_SW_SPI,
        .cmd_bus_config =
            {
                .sw_spi =
                    {
                        .spi_dev = sw_spi,
                        .io_config =
                            {
                                .sclk = {.gpio_dev = gpiob, .pin = ST7701S_CMD_SCLK_PIN},
                                .mosi = {.gpio_dev = gpiob, .pin = ST7701S_CMD_MOSI_PIN},
                                .miso = {.gpio_dev = NULL, .pin = 0},
                                .cs = {.gpio_dev = gpiob, .pin = ST7701S_CMD_CS_PIN},
                            },
                        .spi_freq = ST7701S_CMD_SPI_HZ,
                        .lsb_first = 0,
                        .spi_mode = 0,
                        .use_dc_bit = 1,
                        .dc_zero_on_data = 0,
                    },
            },
        .rst_gpio = gpioa,
        .rst_pin = ST7701S_RST_PIN,
        .panel_init_params = st7701s_venusa_init_sequence,
        .panel_init_params_len = sizeof(st7701s_venusa_init_sequence),
    };

    int ret = lisa_display_attach_bus(display, &config);
    if (ret != LISA_DEVICE_OK) {
        LOGE("Failed to attach VenusA RGB display bus: %d", ret);
        return ret;
    }

    ret = lisa_display_get_capabilities(display, &display_caps);
    if (ret != LISA_DEVICE_OK) {
        LOGE("Failed to get VenusA display capabilities: %d", ret);
        return ret;
    }

    display_device = display;
    LOGI("VenusA ST7701S display: %u x %u", display_caps.width, display_caps.height);
    return 0;
}

int display_port_show_rgb565(const uint8_t *pixels, uint16_t width, uint16_t height)
{
    if (!display_device || !pixels) {
        return LISA_DEVICE_ERR_NOT_READY;
    }
    /* VenusA RGB updates a complete frame, so compose the image on a black 480x800 canvas. */
    size_t frame_size = (size_t)display_caps.width * display_caps.height * sizeof(uint16_t);
    uint16_t *frame = (uint16_t *)exram_malloc(32, frame_size);
    if (!frame) {
        LOGE("Failed to allocate VenusA RGB frame (%u bytes)", (unsigned int)frame_size);
        return LISA_DEVICE_ERR_NO_MEM;
    }
    memset(frame, 0, frame_size);

    int ret = compose_portrait_frame((const uint16_t *)pixels, width, height, frame, display_caps.width,
                                     display_caps.height);
    if (ret != LISA_DEVICE_OK) {
        exram_free(frame);
        return ret;
    }

    lisa_display_buffer_desc_t desc = {
        .width = display_caps.width,
        .height = display_caps.height,
        .pitch = display_caps.width * sizeof(uint16_t),
        .buf_size = (uint32_t)frame_size,
    };

    ret = lisa_display_write(display_device, 0, 0, &desc, frame);
    if (ret == LISA_DEVICE_OK) {
        ret = lisa_display_blanking_off(display_device);
    }

    /* The VenusA RGB driver copies writes into its own PSRAM double buffers. */
    exram_free(frame);
    return ret;
}
