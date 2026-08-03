/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "lisa_pm_dc_rtc"
#include <lisa_log.h>

#include <stdbool.h>
#include <stdint.h>

#include "FreeRTOS.h"
#include "task.h"

#include "lisa_device.h"
#include "lisa_pm.h"
#include "lisa_rtc.h"

#define RTC_DEVICE_NAME       "rtc0"
#define RTC_ALARM_ID          0U
#define RTC_WAKEUP_DELAY_S    3U
#define RTC_TEST_TIMEOUT_S    8U

static lisa_device_t *g_rtc;
static volatile bool g_rtc_alarm_seen;
static volatile bool g_rtc_wakeup_verified;
static volatile bool g_rtc_wakeup_failed;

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

static uint8_t rtc_days_in_month(uint16_t year, uint8_t month)
{
    static const uint8_t days[] = {31U, 28U, 31U, 30U, 31U, 30U,
                                   31U, 31U, 30U, 31U, 30U, 31U};

    if (month == 2U && ((year & 3U) == 0U)) {
        return 29U;
    }
    return days[month - 1U];
}

static bool rtc_time_valid(const lisa_rtc_time_t *time)
{
    return time != NULL && time->year <= 127U &&
           time->month >= 1U && time->month <= 12U &&
           time->day >= 1U && time->day <= rtc_days_in_month(time->year, time->month) &&
           time->weekday <= 6U && time->hour <= 23U &&
           time->minute <= 59U && time->second <= 59U;
}

/* Convert a relative delay into an absolute alarm without using Calendar HAL. */
static int rtc_alarm_after(const lisa_rtc_time_t *now,
                           uint32_t delay_s,
                           lisa_rtc_alarm_t *alarm)
{
    uint32_t carry_days;
    uint32_t total_seconds;

    if (!rtc_time_valid(now) || !alarm) {
        return -1;
    }

    total_seconds = (uint32_t)now->second + delay_s;
    alarm->second = (uint8_t)(total_seconds % 60U);
    total_seconds = (total_seconds / 60U) + now->minute;
    alarm->minute = (uint8_t)(total_seconds % 60U);
    total_seconds = (total_seconds / 60U) + now->hour;
    alarm->hour = (uint8_t)(total_seconds % 24U);
    carry_days = total_seconds / 24U;

    alarm->year = now->year;
    alarm->month = now->month;
    alarm->day = now->day;
    alarm->weekday = LISA_RTC_ALARM_IGNORE_WEEKDAY;

    while (carry_days != 0U) {
        uint8_t month_days = rtc_days_in_month(alarm->year, alarm->month);
        uint32_t days_left = (uint32_t)month_days - alarm->day;

        if (carry_days <= days_left) {
            alarm->day = (uint8_t)(alarm->day + carry_days);
            break;
        }

        carry_days -= days_left + 1U;
        alarm->day = 1U;
        if (++alarm->month > 12U) {
            alarm->month = 1U;
            if (++alarm->year > 127U) {
                return -1;
            }
        }
    }

    return 0;
}

static void rtc_event_callback(uint32_t event, void *user_data)
{
    (void)user_data;

    if (event & LISA_RTC_EVENT_ALARM) {
        g_rtc_alarm_seen = true;
    }
}

static void rtc_wakeup_cleanup(void)
{
    if (g_rtc == NULL) {
        return;
    }

    (void)lisa_device_wakeup_enable(g_rtc, false);
    (void)lisa_rtc_clear_wakeup(g_rtc, RTC_ALARM_ID);
    (void)lisa_rtc_enable_alarm(g_rtc, RTC_ALARM_ID, false);
}

static void app_after_wake(void *user_data, lisa_pm_wakeup_cause_t cause)
{
    int ret;

    (void)user_data;
    LOGI("after_wake cause=%s alarm_seen=%d", wakeup_cause_str(cause),
         g_rtc_alarm_seen ? 1 : 0);

    if (cause != LISA_PM_WAKEUP_RTC || !g_rtc_alarm_seen) {
        g_rtc_wakeup_failed = true;
        LOGE("RTC WAKEUP TEST FAIL: cause=%s alarm_seen=%d",
             wakeup_cause_str(cause), g_rtc_alarm_seen ? 1 : 0);
        goto stop_test;
    }

    ret = lisa_pm_set_system_policy(LISA_PM_SYSTEM_POLICY_ACTIVE);
    if (ret != 0) {
        g_rtc_wakeup_failed = true;
        LOGE("RTC WAKEUP TEST FAIL: set ACTIVE failed: %d", ret);
        return;
    }

    rtc_wakeup_cleanup();
    g_rtc_wakeup_verified = true;
    LOGI("RTC LIGHT SLEEP WAKEUP TEST PASS");
    return;

stop_test:
    (void)lisa_pm_set_system_policy(LISA_PM_SYSTEM_POLICY_ACTIVE);
    rtc_wakeup_cleanup();
}

int main(int argc, char **argv)
{
    lisa_pm_sleep_callback_t pm_cb = {
        .before_sleep = NULL,
        .after_wake = app_after_wake,
        .user_data = NULL,
    };
    lisa_rtc_time_t now;
    lisa_rtc_alarm_t alarm;
    int ret;

    (void)argc;
    (void)argv;

    LOGI("=== lisa_pm dual_core RTC light sleep wakeup CP ===");

    ret = lisa_pm_init();
    if (ret != 0) {
        LOGE("lisa_pm_init failed: %d", ret);
        return -1;
    }

    g_rtc = lisa_device_get(RTC_DEVICE_NAME);
    if (!lisa_device_ready(g_rtc)) {
        LOGE("%s device is not ready", RTC_DEVICE_NAME);
        return -1;
    }

    ret = lisa_rtc_set_callback(g_rtc, rtc_event_callback, NULL);
    if (ret != LISA_DEVICE_OK) {
        LOGE("set RTC callback failed: %d", ret);
        return -1;
    }

    ret = lisa_rtc_get_time(g_rtc, &now);
    if (ret != LISA_DEVICE_OK) {
        LOGE("get RTC time failed: %d", ret);
        return -1;
    }

    if (!rtc_time_valid(&now)) {
        /* A fresh board may have no valid Calendar date yet. */
        now = (lisa_rtc_time_t){
            .year = 26U,
            .month = 1U,
            .day = 1U,
            .weekday = LISA_RTC_WEEKDAY_THURSDAY,
            .hour = 0U,
            .minute = 0U,
            .second = 0U,
        };
        ret = lisa_rtc_set_time(g_rtc, &now);
        if (ret != LISA_DEVICE_OK) {
            LOGE("initialize invalid RTC time failed: %d", ret);
            return -1;
        }
        LOGI("RTC time was invalid; initialized a test baseline");
    }

    ret = rtc_alarm_after(&now, RTC_WAKEUP_DELAY_S, &alarm);
    if (ret != 0) {
        LOGE("calculate RTC alarm failed");
        return -1;
    }

    ret = lisa_rtc_set_alarm(g_rtc, RTC_ALARM_ID, &alarm);
    if (ret != LISA_DEVICE_OK) {
        LOGE("set RTC alarm failed: %d", ret);
        return -1;
    }

    ret = lisa_rtc_enable_alarm(g_rtc, RTC_ALARM_ID, true);
    if (ret != LISA_DEVICE_OK) {
        LOGE("enable RTC alarm failed: %d", ret);
        return -1;
    }

    ret = lisa_rtc_configure_wakeup(g_rtc, RTC_ALARM_ID);
    if (ret != LISA_DEVICE_OK) {
        LOGE("configure RTC wakeup failed: %d", ret);
        rtc_wakeup_cleanup();
        return -1;
    }

    ret = lisa_device_wakeup_enable(g_rtc, true);
    if (ret != LISA_DEVICE_OK) {
        LOGE("enable RTC device wakeup failed: %d", ret);
        rtc_wakeup_cleanup();
        return -1;
    }

    ret = lisa_pm_set_system_policy(LISA_PM_SYSTEM_POLICY_ACTIVE);
    if (ret != 0) {
        LOGE("set initial ACTIVE policy failed: %d", ret);
        rtc_wakeup_cleanup();
        return -1;
    }

    ret = lisa_pm_sleep_callback_register(&pm_cb);
    if (ret != 0) {
        LOGE("register PM sleep callback failed: %d", ret);
        rtc_wakeup_cleanup();
        return -1;
    }

    LOGI("RTC alarm set: 20%02u-%02u-%02u %02u:%02u:%02u (+%u s)",
         alarm.year, alarm.month, alarm.day, alarm.hour, alarm.minute,
         alarm.second, RTC_WAKEUP_DELAY_S);

    ret = lisa_pm_set_system_policy(LISA_PM_SYSTEM_POLICY_AUTO_LIGHT_SLEEP);
    if (ret != 0) {
        LOGE("set AUTO_LIGHT_SLEEP failed: %d", ret);
        rtc_wakeup_cleanup();
        return -1;
    }

    LOGI("AUTO_LIGHT_SLEEP enabled; RTC wakeup expected in %u s",
         RTC_WAKEUP_DELAY_S);

    vTaskDelay(pdMS_TO_TICKS(RTC_TEST_TIMEOUT_S * 1000U));

    if (!g_rtc_wakeup_verified && !g_rtc_wakeup_failed) {
        g_rtc_wakeup_failed = true;
        LOGE("RTC WAKEUP TEST FAIL: no RTC wakeup within %u s",
             RTC_TEST_TIMEOUT_S);
        (void)lisa_pm_set_system_policy(LISA_PM_SYSTEM_POLICY_ACTIVE);
        rtc_wakeup_cleanup();
    }

    vTaskSuspend(NULL);
    return 0;
}
