/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "lisa_pm_dc_aon"
#include <lisa_log.h>

#include <stdint.h>

#include "FreeRTOS.h"
#include "task.h"

#include "lisa_device.h"
#include "lisa_hwtimer.h"
#include "lisa_pm.h"

#define AON_TIMER_DEVICE_NAME "aon_timer"
#define AON_TIMER_CHANNEL     0U
#define AON_WAKEUP_PERIOD_S   3U

static lisa_device_t *g_aon_timer;
static volatile uint32_t g_timer_callback_count;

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

static void aon_timer_callback(void *user_data)
{
    volatile uint32_t *count = (volatile uint32_t *)user_data;

    (*count)++;
}

static int setup_aon_timer_wakeup(void)
{
    lisa_hwtimer_capabilities_t caps;
    uint32_t count;
    int ret;

    g_aon_timer = lisa_device_get(AON_TIMER_DEVICE_NAME);
    if (!lisa_device_ready(g_aon_timer) ||
        !lisa_device_wakeup_is_capable(g_aon_timer)) {
        LOGE("%s is not ready or wakeup-capable", AON_TIMER_DEVICE_NAME);
        return -1;
    }

    ret = lisa_hwtimer_get_capabilities(g_aon_timer, &caps);
    if (ret != 0) {
        LOGE("get AON timer capabilities failed: %d", ret);
        return -1;
    }

    ret = lisa_hwtimer_set_frequency(g_aon_timer, AON_TIMER_CHANNEL,
                                     caps.max_freq_hz);
    if (ret != 0) {
        LOGE("set AON timer frequency failed: %d", ret);
        return -1;
    }

    ret = lisa_hwtimer_set_callback(g_aon_timer, AON_TIMER_CHANNEL,
                                    aon_timer_callback,
                                    (void *)&g_timer_callback_count);
    if (ret != 0) {
        LOGE("set AON timer callback failed: %d", ret);
        return -1;
    }

    ret = lisa_hwtimer_configure_wakeup(g_aon_timer, AON_TIMER_CHANNEL);
    if (ret != 0) {
        LOGE("configure AON timer wakeup failed: %d", ret);
        return -1;
    }

    ret = lisa_device_wakeup_enable(g_aon_timer, true);
    if (ret != 0) {
        LOGE("enable AON timer wakeup failed: %d", ret);
        return -1;
    }

    count = caps.max_freq_hz * AON_WAKEUP_PERIOD_S;
    ret = lisa_hwtimer_start(g_aon_timer, AON_TIMER_CHANNEL, count,
                             LISA_HWTIMER_MODE_PERIODIC);
    if (ret != 0) {
        LOGE("start AON timer failed: %d", ret);
        return -1;
    }

    LOGI("AON timer periodic wakeup enabled: period=%u s count=%lu freq=%lu Hz",
         AON_WAKEUP_PERIOD_S, (unsigned long)count,
         (unsigned long)caps.max_freq_hz);
    return 0;
}

static void app_after_wake(void *user_data, lisa_pm_wakeup_cause_t cause)
{
    (void)user_data;

    LOGI("after_wake cause=%s callback_count=%lu",
         wakeup_cause_str(cause),
         (unsigned long)g_timer_callback_count);
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    LOGI("=== lisa_pm dual_core AON timer wakeup CP ===");

    if (lisa_pm_init() != 0) {
        LOGE("lisa_pm_init failed");
        return -1;
    }

    if (lisa_pm_set_system_policy(LISA_PM_SYSTEM_POLICY_ACTIVE) != 0) {
        LOGE("set initial ACTIVE policy failed");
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

    if (setup_aon_timer_wakeup() != 0) {
        return -1;
    }

    if (lisa_pm_set_system_policy(LISA_PM_SYSTEM_POLICY_AUTO_LIGHT_SLEEP) != 0) {
        LOGE("set AUTO_LIGHT_SLEEP failed");
        return -1;
    }

    LOGI("AUTO_LIGHT_SLEEP enabled; waiting for AON timer wakeup");

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }

    return 0;
}
