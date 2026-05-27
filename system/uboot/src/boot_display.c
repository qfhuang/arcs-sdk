/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "boot_display.h"
#include "boot_ota_img.h"
#include "boot_recovery_img.h"

#include "lisa_device.h"
#include "lisa_display.h"

#include "board.h"
#include "IOMuxManager.h"
#include "syslog.h"

#define BOOT_DISPLAY_BRIGHTNESS  100
#define BOOT_DISPLAY_BL_POLARITY LISA_DISPLAY_BLACKLIGHT_POLARITY_LOW

/* 板级常量按 CONFIG_BOARD_<X> 分支选取。CONFIG_BOARD_<X> 由
 * cmake/boot_standalone.cmake 根据 CMake BOARD 变量注入。新增板型：
 * 1) Kconfig.public 加 config BOARD_<X> 声明；
 * 2) 这里加一段 #elif；
 * 3) 如果新板要软 CS，参考 ARCS_EVB 写自己的 lisa_<bus>_pinmux 弱覆盖。 */
#if defined(CONFIG_BOARD_ARCS_EVB)
#define BOOT_DISPLAY_WIDTH               320
#define BOOT_DISPLAY_HEIGHT              240
#define BOOT_DISPLAY_MADCTL              0xA0
#define BOOT_DISPLAY_SPI_DEVICE          "spi1"
#define BOOT_DISPLAY_CS_GPIO_DEVICE      "gpiob"
#define BOOT_DISPLAY_DC_GPIO_DEVICE      "gpiob"
#define BOOT_DISPLAY_RST_GPIO_DEVICE     "gpioa"
#define BOOT_DISPLAY_LCD_CS_PIN          5
#define BOOT_DISPLAY_PWM_CHANNEL         0
#define BOOT_DISPLAY_LCD_SPI_CLK_PIN     3
#define BOOT_DISPLAY_LCD_SPI_DATA_PIN    1
#elif defined(CONFIG_BOARD_ARCS_MINI)
#define BOOT_DISPLAY_WIDTH               240
#define BOOT_DISPLAY_HEIGHT              240
#define BOOT_DISPLAY_MADCTL              0x60
#define BOOT_DISPLAY_SPI_DEVICE          "spi0"
#define BOOT_DISPLAY_CS_GPIO_DEVICE      "gpioa"
#define BOOT_DISPLAY_DC_GPIO_DEVICE      "gpioa"
#define BOOT_DISPLAY_RST_GPIO_DEVICE     "gpiob"
#define BOOT_DISPLAY_LCD_CS_PIN          LCD_CS_PIN
#define BOOT_DISPLAY_PWM_CHANNEL         1
#else
#error "BOOT_DISPLAY needs a known board (CONFIG_BOARD_<X>); did boot_standalone.cmake inject the right config?"
#endif

/* scatload_psram 会把 .psram.bss 清 0，main.c 后续还做了 PSRAM 的 DCache flush，
 * 所以这块缓冲 boot 到我们手里时就是可以直接给 DMA 用的全零数据。*/
#define BOOT_DISPLAY_CLEAR_ROWS 10
__attribute__((section(".psram.bss")))
static uint16_t s_clear_buf[BOOT_DISPLAY_WIDTH * BOOT_DISPLAY_CLEAR_ROWS];

#define BOOT_OTA_BAR_WIDTH  140
#define BOOT_OTA_BAR_HEIGHT 6
#define BOOT_OTA_BAR_X      ((BOOT_DISPLAY_WIDTH - BOOT_OTA_BAR_WIDTH) / 2)
#define BOOT_OTA_BAR_Y \
    (BOOT_DISPLAY_HEIGHT / 2 + BOOT_OTA_HEIGHT / 2 + 16)

__attribute__((section(".psram.bss")))
static uint16_t s_bar_buf[BOOT_OTA_BAR_WIDTH * BOOT_OTA_BAR_HEIGHT];

/* 复制 ST7789P3 内置初始化序列，只改 MADCTL，让 boot 直接按板级横屏方向写入。*/
static const uint8_t s_panel_init_seq[] = {
    0xB2, 5, 0x0C, 0x0C, 0x00, 0x33, 0x33,
    0x35, 1, 0x00,
    0x36, 1, BOOT_DISPLAY_MADCTL,
    0x3A, 1, 0x05,
    0xB7, 1, 0x55,
    0xBB, 1, 0x16,
    0xC0, 1, 0x2C,
    0xC2, 1, 0x01,
    0xC3, 1, 0x13,
    0xC6, 1, 0x0F,
    0xD0, 3, 0xA7, 0xA4, 0xA1,
    0xD6, 1, 0xA1,
    0xE0, 14, 0xF0, 0x06, 0x0E, 0x08, 0x08, 0x04, 0x37, 0x43, 0x4C, 0x36, 0x12, 0x12, 0x2C, 0x34,
    0xE1, 14, 0xF0, 0x0D, 0x12, 0x0C, 0x0A, 0x16, 0x37, 0x43, 0x4C, 0x39, 0x14, 0x15, 0x2E, 0x36,
};

static lisa_device_t *s_display_device = NULL;

#if defined(CONFIG_BOARD_ARCS_EVB)
/* ARCS_EVB 用软 CS (cs_gpio)：必须把 PIN 5 从 board 默认的 SPI peripheral CS
 * (ALTER6) 改回 GPIO；CLK/DATA 仍走 SPI ALTER6。这两个函数覆盖 board
 * pinmux.c 里的 weak 默认。*/
void lisa_gpiob_pinmux(void)
{
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_B, LCD_TE_PIN, CSK_IOMUX_FUNC_DEFAULT);
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_B, LED_PIN, CSK_IOMUX_FUNC_DEFAULT);
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_B, CAMERA_PWDN_PIN, CSK_IOMUX_FUNC_DEFAULT);
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_B, LCD_CD_PIN, CSK_IOMUX_FUNC_DEFAULT);
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_B, BOOT_DISPLAY_LCD_CS_PIN, CSK_IOMUX_FUNC_DEFAULT);
}

void lisa_spi1_pinmux(void)
{
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_B, BOOT_DISPLAY_LCD_SPI_CLK_PIN, CSK_IOMUX_FUNC_ALTER6);
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_B, BOOT_DISPLAY_LCD_SPI_DATA_PIN, CSK_IOMUX_FUNC_ALTER6);
}
#endif

void boot_display_init(void)
{
    if (s_display_device != NULL) {
        return;
    }

    s_display_device = lisa_device_get("display");
    if (!lisa_device_ready(s_display_device)) {
        printk("display: device not ready\n");
        s_display_device = NULL;
        return;
    }

    lisa_device_t *cs_gpio_dev = lisa_device_get(BOOT_DISPLAY_CS_GPIO_DEVICE);
    lisa_device_t *dc_gpio_dev = lisa_device_get(BOOT_DISPLAY_DC_GPIO_DEVICE);
    lisa_device_t *rst_gpio_dev = lisa_device_get(BOOT_DISPLAY_RST_GPIO_DEVICE);

    lisa_display_config_t display_config = {
        .bus_type = LISA_DISPLAY_BUS_SPI_4WIRE,
        .bus_config =
            {
                .spi_4wire =
                    {
                        .spi_dev = lisa_device_get(BOOT_DISPLAY_SPI_DEVICE),
                        .cs_gpio = cs_gpio_dev,
                        .cs_pin = BOOT_DISPLAY_LCD_CS_PIN,
                        .dc_gpio = dc_gpio_dev,
                        .dc_pin = LCD_CD_PIN,
                        .spi_freq = 50 * 1000 * 1000,
                    },
            },
        .backlight =
            {
                .type = LISA_DISPLAY_BACKLIGHT_TYPE_PWM,
                .blacklight_polarity = BOOT_DISPLAY_BL_POLARITY,
                .config.pwm =
                    {
                        .channel = BOOT_DISPLAY_PWM_CHANNEL,
                        .dev = lisa_device_get("pwm0"),
                        .freq = 2000,
                    },
            },
        .rst_gpio = rst_gpio_dev,
        .rst_pin = LCD_RST_PIN,
        .panel_init_params = s_panel_init_seq,
        .panel_init_params_len = sizeof(s_panel_init_seq),
    };

    if (lisa_display_attach_bus(s_display_device, &display_config) != 0) {
        printk("display: attach bus failed\n");
        s_display_device = NULL;
        return;
    }

    /* DISPLAY_ON / 背光延迟到写完内容再开，避免闪花屏。*/
}

static void show_centered_image(const uint8_t *data, uint16_t w, uint16_t h, size_t bytes)
{
    if (s_display_device == NULL) {
        return;
    }

    lisa_display_buffer_desc_t desc = {
        .width = BOOT_DISPLAY_WIDTH,
        .height = BOOT_DISPLAY_CLEAR_ROWS,
        .pitch = BOOT_DISPLAY_WIDTH,
        .buf_size = sizeof(s_clear_buf),
    };

    for (uint16_t y = 0; y < BOOT_DISPLAY_HEIGHT; y += BOOT_DISPLAY_CLEAR_ROWS) {
        lisa_display_write(s_display_device, 0, y, &desc, s_clear_buf);
    }

    desc.width = w;
    desc.height = h;
    desc.pitch = w;
    desc.buf_size = bytes;

    uint16_t img_x = (BOOT_DISPLAY_WIDTH - w) / 2;
    uint16_t img_y = (BOOT_DISPLAY_HEIGHT - h) / 2;
    lisa_display_write(s_display_device, img_x, img_y, &desc, data);

    lisa_display_blanking_off(s_display_device);
    lisa_display_set_brightness(s_display_device, BOOT_DISPLAY_BRIGHTNESS);
}

void boot_display_show_recovery(void)
{
    show_centered_image(boot_recovery_img_data, BOOT_RECOVERY_IMG_WIDTH,
                        BOOT_RECOVERY_IMG_HEIGHT, sizeof(boot_recovery_img_data));
}

void boot_display_show_ota(void)
{
    show_centered_image(boot_ota_img_data, BOOT_OTA_WIDTH, BOOT_OTA_HEIGHT,
                        sizeof(boot_ota_img_data));

    for (size_t i = 0; i < BOOT_OTA_BAR_WIDTH * BOOT_OTA_BAR_HEIGHT; i++) {
        s_bar_buf[i] = 0xFFFFu;
    }
}

void boot_display_ota_progress(uint8_t percent)
{
    static uint8_t last_pct = 0xFFu;

    if (s_display_device == NULL) {
        return;
    }
    if (percent > 100u) {
        percent = 100u;
    }
    if (percent == last_pct) {
        return;
    }
    last_pct = percent;

    uint16_t fill_w = (uint16_t)((uint32_t)BOOT_OTA_BAR_WIDTH * percent / 100u);
    if (fill_w == 0u) {
        return;
    }

    /* 进度条整体是全白 buffer，发 fill_w × BAR_H 大小过去就是一块
     * 填充的白矩形，驱动按 width*height 个像素线性取值，不关心我们
     * 内存里怎么排布——全白的话怎么切都是白的。*/
    lisa_display_buffer_desc_t desc = {
        .width = fill_w,
        .height = BOOT_OTA_BAR_HEIGHT,
        .pitch = fill_w,
        .buf_size = (uint32_t)fill_w * BOOT_OTA_BAR_HEIGHT * sizeof(uint16_t),
    };
    lisa_display_write(s_display_device, BOOT_OTA_BAR_X, BOOT_OTA_BAR_Y, &desc, s_bar_buf);
}
