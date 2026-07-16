/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdbool.h>
#include <stdint.h>

#include "FreeRTOS.h"
#include "IOMuxManager.h"
#include "lisa_device.h"
#include "lisa_display.h"
#include "lisa_thread.h"
#include "lisa_touch.h"
#include "lv_demos.h"
#include "lv_port_disp.h"
#include "lv_port_indev.h"
#include "task.h"

#define LOG_TAG "lvgl8_benchmark_rgb"
#include <lisa_log.h>

#if !defined(CONFIG_BOARD_VENUSA_RD_EVB)
/* 本示例目前仅适配 venusa_rd_evb */
#error "This sample targets venusa_rd_evb with an ST7701S RGB display"
#endif

#define DISPLAY_DEVICE_NAME "display"      /**< LISA Display 设备名称 */
#define RGB_DEVICE_NAME     "rgb0"         /**< LISA RGB 控制器设备名称 */
#define GPIOA_DEVICE_NAME   "gpioa"        /**< ST7701S 与 FT6236 所属 GPIO 设备名称 */
#define GPIOB_DEVICE_NAME   "gpiob"        /**< ST7701S 命令通道 GPIO 设备名称 */
#define SW_SPI_DEVICE_NAME  "spi_sw0"      /**< ST7701S 软件 SPI 设备名称 */
#define TOUCH_DEVICE_NAME   "touch_ft6236" /**< FT6236 触摸设备名称 */
#define TOUCH_I2C_NAME      "i2c1"         /**< FT6236 使用的 I2C 控制器名称 */

#define ST7701S_RST_PIN 0 /**< ST7701S 复位引脚号，硬件连接到 PA0 */
#define FT6236_INT_PIN  1 /**< FT6236 中断引脚号，硬件连接到 PA1 */

#define FT6236_I2C_PAD     CSK_IOMUX_PAD_B       /**< FT6236 I2C 所在 IOMUX pad */
#define FT6236_I2C_FUNC    CSK_IOMUX_FUNC_ALTER8 /**< FT6236 I2C 使用的 IOMUX 功能 */
#define FT6236_I2C_SDA_PIN 1                     /**< FT6236 I2C SDA，映射到 PB1 */
#define FT6236_I2C_SCL_PIN 2                     /**< FT6236 I2C SCL，映射到 PB2 */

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
 * @brief 配置 ST7701S 复位和 FT6236 中断引脚的 pinmux
 */
void lisa_gpioa_pinmux(void)
{
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, ST7701S_RST_PIN, CSK_IOMUX_FUNC_ALTER1);
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, FT6236_INT_PIN, CSK_IOMUX_FUNC_ALTER1);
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
 * @brief 配置 FT6236 I2C1 引脚的 pinmux
 */
void lisa_i2c1_pinmux(void)
{
    IOMuxManager_PinConfigure(FT6236_I2C_PAD, FT6236_I2C_SDA_PIN, FT6236_I2C_FUNC);
    IOMuxManager_PinConfigure(FT6236_I2C_PAD, FT6236_I2C_SCL_PIN, FT6236_I2C_FUNC);
}

static lisa_device_t *display_device;

static int init_rgb_display(void)
{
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
        return ret;
    }

    display_device = display;
    return 0;
}

static int init_ft6236_touch(void)
{
    lisa_device_t *touch = lisa_device_get(TOUCH_DEVICE_NAME);
    lisa_device_t *i2c = lisa_device_get(TOUCH_I2C_NAME);
    lisa_device_t *gpioa = lisa_device_get(GPIOA_DEVICE_NAME);

    if (!lisa_device_ready(touch) || !lisa_device_ready(i2c) || !lisa_device_ready(gpioa)) {
        LOGE("Required touch device not ready: touch=%p i2c=%p gpioa=%p", (void *)touch, (void *)i2c, (void *)gpioa);
        return -1;
    }

    lisa_touch_bus_config_t bus_config = {
        .bus_type = LISA_TOUCH_BUS_I2C,
        .config.i2c =
            {
                .i2c_dev = i2c,
                .int_gpio = gpioa,
                .int_pin = FT6236_INT_PIN,
                .rst_gpio = NULL,
                .rst_pin = 0,
            },
    };

    int ret = lisa_touch_attach_bus(touch, &bus_config);
    if (ret != LISA_DEVICE_OK) {
        LOGE("Failed to attach FT6236 touch bus: %d", ret);
        return ret;
    }

    lv_port_indev_init(touch);
    return 0;
}

static void task_ui(void *pvParameters)
{
    (void)pvParameters;

    lv_demo_benchmark();
    LOGI("LVGL8 benchmark RGB start");

    lv_task_handler();
    lisa_display_blanking_off(display_device);

    while (1) {
        uint32_t wait_time = lv_task_handler();
        lisa_thread_mdelay(wait_time);
    }
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    LOGI("=== LVGL8 Benchmark RGB ST7701S example ===");

    lv_init();

    int ret = init_rgb_display();
    if (ret != 0) {
        return ret;
    }

    lv_port_disp_init(display_device);

    ret = init_ft6236_touch();
    if (ret != 0) {
        return ret;
    }

    BaseType_t task_ret = xTaskCreate(task_ui, "task_ui", 4 * 1024, NULL, configMAX_PRIORITIES - 2, NULL);
    if (task_ret != pdPASS) {
        LOGE("Failed to create UI task");
        return -1;
    }

    return 0;
}
