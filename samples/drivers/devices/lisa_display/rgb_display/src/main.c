/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file main.c
 * @brief LISA Display RGB ST7701S 示例
 *
 * 演示如何通过 LISA Display 统一接口驱动 venusa_rd_evb 上的
 * ST7701S RGB 屏幕，RGB 数据通道负责刷屏，SDIO pad 模拟 9-bit SPI
 * 命令通道负责面板初始化
 */

#define LOG_TAG "rgb_display"
#include <lisa_log.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "IOMuxManager.h"
#include "lisa_device.h"
#include "lisa_display.h"
#include "lisa_mem.h"
#include "lisa_thread.h"

#if !defined(CONFIG_BOARD_VENUSA_RD_EVB)
/* 本示例目前仅适配 venusa_rd_evb */
#error "This sample targets venusa_rd_evb with an ST7701S RGB display."
#endif

#define DISPLAY_DEVICE_NAME "display" /**< LISA Display 设备名称 */
#define RGB_DEVICE_NAME     "rgb0"    /**< LISA RGB 控制器设备名称 */
#define GPIOA_DEVICE_NAME   "gpioa"   /**< ST7701S 复位引脚所属 GPIO 设备名称 */
#define GPIOB_DEVICE_NAME   "gpiob"   /**< ST7701S 命令通道所属 GPIO 设备名称 */
#define SW_SPI_DEVICE_NAME  "spi_sw0" /**< ST7701S 软件 SPI 设备名称 */

#define ST7701S_RST_PIN 0 /**< ST7701S 复位引脚号，硬件连接到 PA0 */

#define ST7701S_CMD_SCLK_PIN 10U    /**< SDIO_CLK 对应 GPIOB 10 */
#define ST7701S_CMD_MOSI_PIN 11U    /**< SDIO_CMD 对应 GPIOB 11 */
#define ST7701S_CMD_CS_PIN   15U    /**< SDIO_DAT3 对应 GPIOB 15 */
#define ST7701S_CMD_SPI_HZ   62500U /**< ST7701S 软件 SPI 命令通道频率 */

#define LCD_WIDTH         CONFIG_PANEL_ST7701S_WIDTH  /**< LCD 横向分辨率 */
#define LCD_HEIGHT        CONFIG_PANEL_ST7701S_HEIGHT /**< LCD 纵向分辨率 */
#define RGB_PCLK_HZ       (33U * 1000U * 1000U)       /**< RGB 像素时钟频率 */
#define RGB_BOUNCE_PIXELS 0U                          /**< RGB bounce buffer 像素数，0 表示整帧双缓冲 */

/* venusa 480x800 ST7701S 初始化参数
 * 注意: 此初始化序列仅在 P0397BR009-V5 RGB屏上验证过，其他屏幕请以屏厂家提供的为准
 */
// clang-format off
static const uint8_t st7701s_venusa_init_sequence[] = {
    // 0x11, 0x0,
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

/**
 * @brief 配置 venusa_rd_evb 上 ST7701S RGB565 数据通道的 pinmux
 *
 */
void lisa_rgb_pinmux(void)
{
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, 2, CSK_IOMUX_FUNC_ALTER21);  /* CLK */
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, 20, CSK_IOMUX_FUNC_ALTER21); /* VS */
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, 19, CSK_IOMUX_FUNC_ALTER21); /* HS */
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

/**
 * @brief 配置 ST7701S 复位引脚的 pinmux
 *
 * @details ST7701S RESET 信号连接到 PA0，并由 `gpioa` 设备在 panel 初始化
 *          流程中完成复位时序控制
 */
void lisa_gpioa_pinmux(void)
{
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, ST7701S_RST_PIN, CSK_IOMUX_FUNC_ALTER1);
}

/**
 * @brief 将 ST7701S 命令通道使用的 SDIO 引脚复用为 GPIOB
 */
void lisa_gpiob_pinmux(void)
{
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_SDIO, 0, CSK_IOMUX_FUNC_ALTER1); /* SDIO_CLK -> GPIOB 10 */
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_SDIO, 1, CSK_IOMUX_FUNC_ALTER1); /* SDIO_CMD -> GPIOB 11 */
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_SDIO, 5, CSK_IOMUX_FUNC_ALTER1); /* SDIO_DAT3 -> GPIOB 15 */
}

/**
 * @brief 使用指定 RGB565 颜色填充整块帧缓冲
 *
 * @param fb 帧缓冲首地址
 * @param color RGB565 颜色值
 * @param pixel_count 需要填充的像素数量
 */
static void fill_color(uint16_t *fb, uint16_t color, size_t pixel_count)
{
    for (size_t i = 0; i < pixel_count; i++) {
        fb[i] = color;
    }
}

/**
 * @brief 绘制 RGB565 彩条测试图案
 *
 * @param fb 帧缓冲首地址
 * @param width 图像宽度，单位为像素
 * @param height 图像高度，单位为像素
 */
static void draw_color_bars(uint16_t *fb, uint16_t width, uint16_t height)
{
    static const uint16_t colors[] = {
        LISA_DISPLAY_COLOR_RED,  LISA_DISPLAY_COLOR_GREEN,   LISA_DISPLAY_COLOR_BLUE,  LISA_DISPLAY_COLOR_YELLOW,
        LISA_DISPLAY_COLOR_CYAN, LISA_DISPLAY_COLOR_MAGENTA, LISA_DISPLAY_COLOR_WHITE, LISA_DISPLAY_COLOR_BLACK,
    };
    const size_t color_count = sizeof(colors) / sizeof(colors[0]);
    const uint16_t bar_width = width / color_count;

    for (uint16_t y = 0; y < height; y++) {
        for (uint16_t x = 0; x < width; x++) {
            size_t color_idx = bar_width ? (x / bar_width) : 0;
            if (color_idx >= color_count) {
                color_idx = color_count - 1;
            }
            fb[(size_t)y * width + x] = colors[color_idx];
        }
    }
}

/**
 * @brief 绘制 RGB565 渐变测试图案
 *
 * @param fb 帧缓冲首地址
 * @param width 图像宽度，单位为像素
 * @param height 图像高度，单位为像素
 */
static void draw_gradient(uint16_t *fb, uint16_t width, uint16_t height)
{
    for (uint16_t y = 0; y < height; y++) {
        for (uint16_t x = 0; x < width; x++) {
            uint8_t r = (uint8_t)((x * 31U) / width);
            uint8_t g = (uint8_t)((y * 63U) / height);
            uint8_t b = (uint8_t)(((x + y) * 31U) / (width + height));
            fb[(size_t)y * width + x] = (uint16_t)((r << 11) | (g << 5) | b);
        }
    }
}

/**
 * @brief 根据图案编号绘制测试画面
 *
 * @param fb 帧缓冲首地址
 * @param width 图像宽度，单位为像素
 * @param height 图像高度，单位为像素
 * @param pattern 图案编号，0~5 分别对应纯色、彩条和渐变图案
 * @param counter 当前图案计数，用于日志输出
 *
 * @return 0 绘制成功
 * @return -1 图案编号无效
 */
static int draw_pattern(uint16_t *fb, uint16_t width, uint16_t height, int pattern, int counter)
{
    const size_t pixel_count = (size_t)width * height;

    switch (pattern) {
    case 0:
        LOGI("Pattern %d: Red screen", counter);
        fill_color(fb, LISA_DISPLAY_COLOR_RED, pixel_count);
        break;
    case 1:
        LOGI("Pattern %d: Green screen", counter);
        fill_color(fb, LISA_DISPLAY_COLOR_GREEN, pixel_count);
        break;
    case 2:
        LOGI("Pattern %d: Blue screen", counter);
        fill_color(fb, LISA_DISPLAY_COLOR_BLUE, pixel_count);
        break;
    case 3:
        LOGI("Pattern %d: White screen", counter);
        fill_color(fb, LISA_DISPLAY_COLOR_WHITE, pixel_count);
        break;
    case 4:
        LOGI("Pattern %d: Color bars", counter);
        draw_color_bars(fb, width, height);
        break;
    case 5:
        LOGI("Pattern %d: Gradient", counter);
        draw_gradient(fb, width, height);
        break;
    default:
        return -1;
    }

    return 0;
}

/**
 * @brief RGB ST7701S 显示样例入口
 *
 * @details 主流程包括获取 `display`、`rgb0`、`gpioa` 设备，配置 RGB 数据总线
 *          和 SDIO pad 软件 9-bit SPI 命令总线，初始化 ST7701S panel
 *          分配 RGB565 帧缓冲并循环刷新测试图案
 *
 * @return 0 正常结束
 * @return -1 初始化、内存分配或首次刷屏失败
 * @return 其他负值 运行中刷新失败时返回底层错误码
 */
int main(void)
{
    LOGI("=== LISA Display RGB ST7701S example ===");

    lisa_device_t *display = lisa_device_get(DISPLAY_DEVICE_NAME);
    lisa_device_t *rgb = lisa_device_get(RGB_DEVICE_NAME);
    lisa_device_t *gpioa = lisa_device_get(GPIOA_DEVICE_NAME);
    lisa_device_t *gpiob = lisa_device_get(GPIOB_DEVICE_NAME);
    lisa_device_t *sw_spi = lisa_device_get(SW_SPI_DEVICE_NAME);
    if (!lisa_device_ready(display) || !lisa_device_ready(rgb) || !lisa_device_ready(gpioa) ||
        !lisa_device_ready(gpiob) || !lisa_device_ready(sw_spi)) {
        LOGE("Required device not ready: display=%p rgb=%p gpioa=%p gpiob=%p sw_spi=%p",
             (void *)display, (void *)rgb, (void *)gpioa, (void *)gpiob, (void *)sw_spi);
        return -1;
    }

    lisa_display_config_t display_config = {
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

    int ret = lisa_display_attach_bus(display, &display_config);
    if (ret != LISA_DEVICE_OK) {
        LOGE("Failed to attach RGB display bus: %d", ret);
        return -1;
    }

    lisa_display_capabilities_t caps;
    ret = lisa_display_get_capabilities(display, &caps);
    if (ret != LISA_DEVICE_OK) {
        LOGE("Failed to get display capabilities: %d", ret);
        return -1;
    }
    LOGI("Display capabilities: %d x %d", caps.width, caps.height);

    const size_t pixel_count = (size_t)caps.width * caps.height;
    const size_t frame_size = pixel_count * sizeof(uint16_t);
    uint16_t *framebuffer = (uint16_t *)lisa_mem_alloc((uint32_t)frame_size);
    if (!framebuffer) {
        LOGE("Failed to allocate framebuffer (%u bytes)", (unsigned int)frame_size);
        return -1;
    }
    LOGI("Framebuffer allocated: %p (size: %u bytes)", (void *)framebuffer, (unsigned int)frame_size);

    lisa_display_buffer_desc_t desc = {
        .width = caps.width,
        .height = caps.height,
        .buf_size = (uint32_t)frame_size,
    };

    draw_pattern(framebuffer, caps.width, caps.height, 0, 0);
    ret = lisa_display_write(display, 0, 0, &desc, framebuffer);
    if (ret != LISA_DEVICE_OK) {
        LOGE("Failed to write initial framebuffer: %d", ret);
        lisa_mem_free(framebuffer);
        return -1;
    }

    ret = lisa_display_blanking_off(display);
    if (ret != LISA_DEVICE_OK) {
        LOGE("Failed to turn display on: %d", ret);
        lisa_mem_free(framebuffer);
        return -1;
    }

    LOGI("Starting pattern display loop");
    int pattern = 1;
    int counter = 1;
    while (1) {
        if (draw_pattern(framebuffer, caps.width, caps.height, pattern, counter) == 0) {
            ret = lisa_display_write(display, 0, 0, &desc, framebuffer);
            if (ret != LISA_DEVICE_OK) {
                LOGE("Failed to update framebuffer: %d", ret);
                break;
            }
        }

        pattern = (pattern + 1) % 6;
        counter++;
        lisa_thread_mdelay(2000);
    }

    lisa_mem_free(framebuffer);
    return ret;
}
