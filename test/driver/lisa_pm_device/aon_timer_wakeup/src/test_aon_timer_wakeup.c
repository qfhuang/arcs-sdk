/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "pm_aon_test"
#include <lisa_log.h>

#include <stdbool.h>
#include <stdint.h>

#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"
#include "lisa_device.h"
#include "lisa_hwtimer.h"
#include "lisa_pm.h"
#include "unity.h"

#define AON_TIMER_DEVICE_NAME "aon_timer"
#define AON_TIMER_CHANNEL     0U
#define WAKEUP_PERIOD_S       1U
#define REQUIRED_WAKEUPS      3U
#define TEST_TIMEOUT_MS       10000U

static lisa_device_t *g_timer;
static SemaphoreHandle_t g_wakeup_done_sem;
static volatile uint32_t g_timer_callback_count;
static volatile uint32_t g_unexpected_cause_count;

static void timer_callback(void *user_data)
{
    volatile uint32_t *count = (volatile uint32_t *)user_data;

    (*count)++;
}

static void app_after_wake(void *user_data, lisa_pm_wakeup_cause_t cause)
{
    (void)user_data;

    if (cause != LISA_PM_WAKEUP_TIMER) {
        g_unexpected_cause_count++;
    }
    LOGI("AON PM wake cause=%d callback_count=%lu",
         (int)cause, (unsigned long)g_timer_callback_count);

    if (g_timer_callback_count >= REQUIRED_WAKEUPS) {
        (void)xSemaphoreGive(g_wakeup_done_sem);
    }
}

static int setup_periodic_wakeup(void)
{
    lisa_hwtimer_capabilities_t caps;
    uint32_t count;
    int ret;

    g_timer = lisa_device_get(AON_TIMER_DEVICE_NAME);
    if (!lisa_device_ready(g_timer) || !lisa_device_wakeup_is_capable(g_timer)) {
        return -1;
    }

    ret = lisa_hwtimer_get_capabilities(g_timer, &caps);
    if (ret != 0) {
        return ret;
    }
    ret = lisa_hwtimer_set_callback(g_timer, AON_TIMER_CHANNEL,
                                    timer_callback,
                                    (void *)&g_timer_callback_count);
    if (ret != 0) {
        return ret;
    }
    ret = lisa_hwtimer_configure_wakeup(g_timer, AON_TIMER_CHANNEL);
    if (ret != 0) {
        return ret;
    }
    ret = lisa_device_wakeup_enable(g_timer, true);
    if (ret != 0) {
        return ret;
    }

    count = caps.max_freq_hz * WAKEUP_PERIOD_S;
    return lisa_hwtimer_start(g_timer, AON_TIMER_CHANNEL, count,
                              LISA_HWTIMER_MODE_PERIODIC);
}

static void cleanup_periodic_wakeup(void)
{
    (void)lisa_pm_set_system_policy(LISA_PM_SYSTEM_POLICY_ACTIVE);
    if (g_timer != NULL) {
        (void)lisa_hwtimer_stop(g_timer, AON_TIMER_CHANNEL);
        (void)lisa_device_wakeup_enable(g_timer, false);
        (void)lisa_hwtimer_clear_wakeup(g_timer, AON_TIMER_CHANNEL);
    }
}

void setUp(void)
{
    g_timer_callback_count = 0;
    g_unexpected_cause_count = 0;
}

void tearDown(void)
{
    cleanup_periodic_wakeup();
}

static void test_aon_timer_wakes_system_periodically(void)
{
    BaseType_t wait_ret;

    TEST_ASSERT_EQUAL_INT(0, setup_periodic_wakeup());

    TEST_ASSERT_EQUAL_INT(0,
                          lisa_pm_set_system_policy(
                              LISA_PM_SYSTEM_POLICY_AUTO_LIGHT_SLEEP));

    wait_ret = xSemaphoreTake(g_wakeup_done_sem,
                              pdMS_TO_TICKS(TEST_TIMEOUT_MS));
    cleanup_periodic_wakeup();

    TEST_ASSERT_EQUAL_INT_MESSAGE(pdTRUE, wait_ret,
                                  "AON timer low-power wakeup timed out");
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(REQUIRED_WAKEUPS,
                                        g_timer_callback_count);
    TEST_ASSERT_EQUAL_UINT32(0U, g_unexpected_cause_count);
}

int main(void)
{
    lisa_pm_sleep_callback_t pm_callback = {
        .before_sleep = NULL,
        .after_wake = app_after_wake,
        .user_data = NULL,
    };
    g_wakeup_done_sem = xSemaphoreCreateBinary();
    if (g_wakeup_done_sem == NULL) {
        return -1;
    }

    if (lisa_pm_init() != 0 ||
        lisa_pm_set_system_policy(LISA_PM_SYSTEM_POLICY_ACTIVE) != 0 ||
        lisa_pm_sleep_callback_register(&pm_callback) != 0) {
        return -1;
    }

    UNITY_BEGIN();
    RUN_TEST(test_aon_timer_wakes_system_periodically);
    return UNITY_END();
}
