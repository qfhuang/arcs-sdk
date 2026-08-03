/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file main.c
 * @brief lisa_pm 双核 GPIO 唤醒示例（CP 核）
 *
 * AP 固件由 remote/ 子工程产出并负责冷启动/PM 唤醒时引导 CP；本文件运行在
 * CP 核，不初始化 WiFi，通过 shell 命令进入 AUTO_LIGHT_SLEEP。GPIOB 是浅睡眠
 * 唤醒源，睡前保持设备和唤醒配置；唤醒后再销毁并重建 GPIOB 运行态资源。
 */

#define LOG_TAG "lisa_pm_dc_gpio"
#include <lisa_log.h>

#include <stdbool.h>
#include <stdint.h>

#include "FreeRTOS.h"
#include "task.h"
#include "IOMuxManager.h"
#include "shell.h"

#include "lisa_pm.h"
#include "lisa_device.h"
#include "lisa_gpio.h"
#include "lisa_shell.h"

#define WAKEUP_GPIO_DEV_NAME        "gpiob"
#define WAKEUP_GPIO_PIN             9

static lisa_device_t *g_wakeup_gpio;

void lisa_gpiob_pinmux(void)
{
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_B, WAKEUP_GPIO_PIN,
                              CSK_IOMUX_FUNC_DEFAULT);
}

static int configure_gpio_input(lisa_device_t *gpiob)
{
    int ret = lisa_gpio_configure(gpiob, WAKEUP_GPIO_PIN,
                                  LISA_GPIO_INPUT | LISA_GPIO_PULL_UP);
    if (ret != 0) {
        LOGE("configure GPIOB_%d input failed: %d", WAKEUP_GPIO_PIN, ret);
        return -1;
    }

    return 0;
}

static int setup_gpio_wakeup_source(void)
{
    int ret;

    g_wakeup_gpio = lisa_device_get(WAKEUP_GPIO_DEV_NAME);
    if (!lisa_device_ready(g_wakeup_gpio) ||
        !lisa_device_wakeup_is_capable(g_wakeup_gpio)) {
        LOGE("%s device is not ready or wakeup-capable", WAKEUP_GPIO_DEV_NAME);
        return -1;
    }

    if (configure_gpio_input(g_wakeup_gpio) != 0) {
        return -1;
    }

    ret = lisa_gpio_configure_wakeup(g_wakeup_gpio, WAKEUP_GPIO_PIN,
                                     LISA_GPIO_WAKEUP_LEVEL_LOW);
    if (ret != 0) {
        LOGE("configure GPIOB_%d wakeup failed: %d", WAKEUP_GPIO_PIN, ret);
        return -1;
    }

    ret = lisa_device_wakeup_enable(g_wakeup_gpio, true);
    if (ret != 0) {
        LOGE("enable GPIOB_%d wakeup failed: %d", WAKEUP_GPIO_PIN, ret);
        return -1;
    }

    LOGI("GPIOB_%d configured as LEVEL_LOW wakeup source", WAKEUP_GPIO_PIN);
    return 0;
}

static void app_after_wake(void *user_data, lisa_pm_wakeup_cause_t cause)
{
    int ret;

    (void)user_data;

    if (lisa_pm_set_system_policy(LISA_PM_SYSTEM_POLICY_ACTIVE) != 0) {
        LOGE("set ACTIVE policy after wake failed");
    }

    LOGI("after_wake cause=%d", (int)cause);

    /* AUTO_LIGHT_SLEEP may power down the GPIO IP while retaining its AON
     * wake route. Rebuild the normal GPIO device only after returning ACTIVE.
     * No device API is called between destroy and reinit. */
    lisa_device_destroy(g_wakeup_gpio);
    LOGI("%s destroyed after wake", WAKEUP_GPIO_DEV_NAME);

    ret = lisa_device_reinit(g_wakeup_gpio);
    if (ret != LISA_DEVICE_OK) {
        LOGE("%s reinit failed after wake: %d", WAKEUP_GPIO_DEV_NAME, ret);
        return;
    }

    if (configure_gpio_input(g_wakeup_gpio) != 0) {
        return;
    }

    LOGI("%s restored after wake", WAKEUP_GPIO_DEV_NAME);
}

static int enter_low_power(void)
{
    int ret;

    if (!lisa_device_ready(g_wakeup_gpio)) {
        LOGE("%s device not ready", WAKEUP_GPIO_DEV_NAME);
        return -1;
    }

    /* Keep the wake-capable device initialized while entering light sleep.
     * The wake configuration is already cached by the GPIO driver; enabling
     * it here also makes a later low_power command idempotent after reinit. */
    ret = lisa_device_wakeup_enable(g_wakeup_gpio, true);
    if (ret != 0) {
        LOGE("enable GPIOB_%d wakeup failed: %d", WAKEUP_GPIO_PIN, ret);
        return -1;
    }

    ret = lisa_pm_set_system_policy(LISA_PM_SYSTEM_POLICY_AUTO_LIGHT_SLEEP);
    if (ret != 0) {
        LOGE("set AUTO_LIGHT_SLEEP failed: %d", ret);
        return -1;
    }

    LOGI("entering AUTO_LIGHT_SLEEP (wake GPIOB_%d)",
         WAKEUP_GPIO_PIN);
    return 0;
}

static int cmd_low_power(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    return enter_low_power();
}
SHELL_EXPORT_CMD(SHELL_CMD_PERMISSION(0) | SHELL_CMD_TYPE(SHELL_TYPE_CMD_MAIN),
                 low_power, cmd_low_power, keep GPIOB_9 wake and enter AUTO_LIGHT_SLEEP);

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    LOGI("=== lisa_pm dual_core gpio_wakeup CP ===");

    if (lisa_shell_init() != 0) {
        LOGE("lisa_shell_init failed");
        return -1;
    }

    if (lisa_pm_init() != 0) {
        LOGE("lisa_pm_init failed");
        return -1;
    }

    if (lisa_pm_set_system_policy(LISA_PM_SYSTEM_POLICY_ACTIVE) != 0) {
        LOGE("set initial ACTIVE policy failed");
        return -1;
    }

    if (setup_gpio_wakeup_source() != 0) {
        return -1;
    }

    lisa_pm_sleep_callback_t pm_cb = {
        .before_sleep = NULL,
        .after_wake = app_after_wake,
        .user_data = NULL,
    };
    if (lisa_pm_sleep_callback_register(&pm_cb) != 0) {
        LOGE("register PM sleep callback failed");
        return -1;
    }

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }

    return 0;
}
