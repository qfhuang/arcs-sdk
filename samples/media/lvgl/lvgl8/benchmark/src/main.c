/*
 * Copyright (c) 2025, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "lisa_device.h"
#include "lisa_display.h"
#include "lv_demos.h"
#include "lv_port_disp.h"
#include "FreeRTOSConfig.h"
#include "IOMuxManager.h"
#include "board.h"

#define LOG_TAG "lvgl8_benchmark"
#include <lisa_log.h>

/*
    为满足不同板型示例场景，重定向设备的pinmux配置
*/
#ifdef CONFIG_BOARD_ARCS_EVB

#define LCD_CS_PIN 13
#define LCD_SPI_CLK_PIN 17
#define LCD_SPI_DATA_PIN 12

void lisa_gpioa_pinmux()
{
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, LCD_RST_PIN, CSK_IOMUX_FUNC_ALTER1);
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, LCD_CS_PIN, CSK_IOMUX_FUNC_DEFAULT);
}

void lisa_gpiob_pinmux()
{
}

void lisa_qspi_lcd_pinmux()
{
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, LCD_SPI_CLK_PIN, CSK_IOMUX_FUNC_ALTER30);
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, LCD_SPI_DATA_PIN, CSK_IOMUX_FUNC_ALTER30);
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, 14, CSK_IOMUX_FUNC_ALTER30);
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, 15, CSK_IOMUX_FUNC_ALTER30);
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, 16, CSK_IOMUX_FUNC_ALTER30);
}

void lisa_pwm_pinmux()
{
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, LCD_PWM_PIN, CSK_IOMUX_FUNC_ALTER12);
}
#endif

lisa_device_t *display_device = NULL;

static void task_ui(void *pvParameters)
{
    extern void lv_demo_benchmark(void);
    lv_demo_benchmark();

    LISA_LOGI(LOG_TAG, "LVGL8 benchmark start");

    // 避免开机花屏
    lv_task_handler();
    lisa_display_blanking_off(display_device);

    while (1) {
        uint32_t wait_time = lv_task_handler();
        lisa_thread_mdelay(wait_time);
    }
}

int main(int argc, char **argv)
{
    lv_init();

    LOGI("%s:%d", __func__, __LINE__);
    lisa_device_t *gpioa_dev = lisa_device_get("gpioa");
    lisa_display_config_t display_config = {
        .bus_type = LISA_DISPLAY_BUS_QSPI,
        .bus_config = {
            .qspi = {
                .qspi_dev = lisa_device_get("qspilcd0"),
                .qspi_freq = 50 * 1000 * 1000,
                .cs_gpio = gpioa_dev,
                .cs_pin = LCD_CS_PIN,
            },
        },
        .backlight = {.type = LISA_DISPLAY_BACKLIGHT_TYPE_PWM, .blacklight_polarity = LISA_DISPLAY_BLACKLIGHT_POLARITY_LOW,
                      .config.pwm = {.channel = 0, .dev = lisa_device_get("pwm0"), .freq = 2000}},
        .rst_gpio = gpioa_dev,
        .rst_pin = LCD_RST_PIN,
    };

    display_device = lisa_device_get("display");
    if (!display_device) {
        LISA_LOGE(LOG_TAG, "Failed to get display device");
        return -1;
    }

    lisa_display_capabilities_t caps;
    lisa_display_attach_bus(display_device, &display_config);
    lisa_display_get_capabilities(display_device, &caps);
    LISA_LOGI(LOG_TAG, "Display capabilities: %d x %d", caps.width, caps.height);

    lv_port_disp_init(display_device);

    xTaskCreate(task_ui, "task_ui", 4 * 1024, NULL, configMAX_PRIORITIES - 2, NULL);

    return 0;
}
