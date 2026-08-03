/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file main.c
 * @brief LISA PM GPIO 深度睡眠示例
 */

#define LOG_TAG "pm_deep_gpio"
#include <lisa_log.h>

#include <stdint.h>

#include "FreeRTOS.h"
#include "IOMuxManager.h"
#include "lisa_device.h"
#include "lisa_gpio.h"
#include "lisa_pm.h"
#include "task.h"

#define GPIO_DEVICE_NAME   "gpiob"
#define GPIO_WAKE_PIN      9U

void lisa_gpiob_pinmux(void)
{
    /* PB09 is gpiob_09 (fun_index 0) in soc/arcs/pinmux.yaml. */
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_B, GPIO_WAKE_PIN,
                              CSK_IOMUX_FUNC_DEFAULT);
}

static const char *wakeup_cause_str(lisa_pm_wakeup_cause_t cause)
{
    switch (cause) {
    case LISA_PM_WAKEUP_TIMER: return "TIMER";
    case LISA_PM_WAKEUP_RTC:   return "RTC";
    case LISA_PM_WAKEUP_BT:    return "BT";
    case LISA_PM_WAKEUP_WIFI:  return "WIFI";
    case LISA_PM_WAKEUP_GPIO:  return "GPIO";
    default:                   return "UNKNOWN";
    }
}

static int setup_gpio_wakeup(void)
{
    lisa_device_t *gpio = lisa_device_get(GPIO_DEVICE_NAME);
    int level;
    int ret;

    if (!lisa_device_ready(gpio) || !lisa_device_wakeup_is_capable(gpio)) {
        LOGE("%s is not ready or wakeup-capable", GPIO_DEVICE_NAME);
        return -1;
    }

    ret = lisa_gpio_configure(gpio, GPIO_WAKE_PIN,
                              LISA_GPIO_INPUT | LISA_GPIO_PULL_UP);
    if (ret != LISA_DEVICE_OK) {
        LOGE("configure GPIOB_%u input failed: %d", GPIO_WAKE_PIN, ret);
        return -1;
    }

    ret = lisa_gpio_configure_wakeup(gpio, GPIO_WAKE_PIN,
                                     LISA_GPIO_WAKEUP_LEVEL_LOW);
    if (ret != LISA_DEVICE_OK) {
        LOGE("configure GPIOB_%u wakeup failed: %d", GPIO_WAKE_PIN, ret);
        return -1;
    }

    ret = lisa_device_wakeup_enable(gpio, true);
    if (ret != LISA_DEVICE_OK) {
        LOGE("enable GPIOB_%u wakeup failed: %d", GPIO_WAKE_PIN, ret);
        return -1;
    }

    LOGI("GPIOB%u LEVEL_LOW wakeup enabled; keep pin high before sleep",
         GPIO_WAKE_PIN);
    return 0;
}

int main(int argc, char **argv)
{
    lisa_pm_wakeup_cause_t cause;
    int32_t gpio_index;
    int ret;

    (void)argc;
    (void)argv;

    LOGI("=== lisa_pm deep sleep GPIO ===");

    ret = lisa_pm_init();
    if (ret != 0) {
        LOGE("lisa_pm_init failed: %d", ret);
        return -1;
    }

    cause = lisa_pm_get_wakeup_cause();
    gpio_index = lisa_pm_get_wakeup_gpio_index();
    LOGI("boot wakeup cause=%s gpio_index=%ld", wakeup_cause_str(cause),
         (long)gpio_index);

    if (setup_gpio_wakeup() != 0) {
        return -1;
    }

    LOGI("entering deep sleep MODE2; drive GPIOB%u low to wake",
         GPIO_WAKE_PIN);
    ret = lisa_pm_set_system_policy(LISA_PM_SYSTEM_POLICY_DEEP_SLEEP);
    LOGE("deep sleep entry returned: %d", ret);

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    return 0;
}
