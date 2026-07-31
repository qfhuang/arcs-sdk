/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file main.c
 * @brief LISA PM RTC 深度睡眠示例
 */

#define LOG_TAG "pm_deep_rtc"
#include <lisa_log.h>

#include <stdbool.h>
#include <stdint.h>

#include "FreeRTOS.h"
#include "lisa_device.h"
#include "lisa_pm.h"
#include "lisa_rtc.h"
#include "task.h"

#define RTC_DEVICE_NAME       "rtc0"
#define RTC_ALARM_ID          0U
#define RTC_WAKE_DELAY_S      10U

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

static bool is_leap_year(uint16_t year)
{
    uint32_t full_year = 2000U + year;

    return (full_year % 4U == 0U && full_year % 100U != 0U) ||
           (full_year % 400U == 0U);
}

static uint8_t days_in_month(uint16_t year, uint8_t month)
{
    static const uint8_t days[] = {
        31U, 28U, 31U, 30U, 31U, 30U,
        31U, 31U, 30U, 31U, 30U, 31U,
    };

    if (month == 2U && is_leap_year(year)) {
        return 29U;
    }
    return days[month - 1U];
}

static int make_alarm_after_seconds(const lisa_rtc_time_t *now,
                                    uint32_t delay_s,
                                    lisa_rtc_alarm_t *alarm)
{
    uint32_t seconds;
    uint32_t days_to_add;

    if (!now || !alarm || now->month < 1U || now->month > 12U ||
        now->day < 1U || now->day > days_in_month(now->year, now->month)) {
        return -1;
    }

    seconds = (uint32_t)now->hour * 3600U +
              (uint32_t)now->minute * 60U + now->second + delay_s;
    days_to_add = seconds / 86400U;

    *alarm = (lisa_rtc_alarm_t){
        .year = now->year,
        .month = now->month,
        .day = now->day,
        .weekday = LISA_RTC_ALARM_IGNORE_WEEKDAY,
        .hour = (uint8_t)((seconds % 86400U) / 3600U),
        .minute = (uint8_t)((seconds % 3600U) / 60U),
        .second = (uint8_t)(seconds % 60U),
    };

    while (days_to_add > 0U) {
        uint8_t month_days = days_in_month(alarm->year, alarm->month);
        uint32_t days_left = month_days - alarm->day + 1U;

        if (days_to_add < days_left) {
            alarm->day = (uint8_t)(alarm->day + days_to_add);
            days_to_add = 0U;
            continue;
        }

        days_to_add -= days_left;
        alarm->day = 1U;
        if (alarm->month == 12U) {
            if (alarm->year == 127U) {
                return -1;
            }
            alarm->year++;
            alarm->month = 1U;
        } else {
            alarm->month++;
        }
    }

    return 0;
}

static int setup_rtc_wakeup(void)
{
    lisa_device_t *rtc = lisa_device_get(RTC_DEVICE_NAME);
    lisa_rtc_time_t now;
    lisa_rtc_alarm_t alarm;
    static const lisa_rtc_time_t default_time = {
        .year = 0U,
        .month = 1U,
        .day = 1U,
        .weekday = LISA_RTC_WEEKDAY_SATURDAY,
        .hour = 0U,
        .minute = 0U,
        .second = 0U,
    };
    int ret;

    if (!lisa_device_ready(rtc) || !lisa_device_wakeup_is_capable(rtc)) {
        LOGE("%s is not ready or wakeup-capable", RTC_DEVICE_NAME);
        return -1;
    }

    ret = lisa_rtc_get_time(rtc, &now);
    if (ret != LISA_DEVICE_OK) {
        LOGE("get RTC time or calculate alarm failed: %d", ret);
        return -1;
    }

    /* A POR may leave the calendar fields invalid even though the HAL read
     * succeeds. Seed a valid epoch so the fixed +10 s alarm can be used. */
    if (now.month < 1U || now.month > 12U ||
        now.day < 1U || now.day > days_in_month(now.year, now.month)) {
        ret = lisa_rtc_set_time(rtc, &default_time);
        if (ret != LISA_DEVICE_OK) {
            LOGE("initialize RTC time failed: %d", ret);
            return -1;
        }
        now = default_time;
        LOGI("RTC time was invalid; initialized to 2000-01-01 00:00:00");
    }

    if (make_alarm_after_seconds(&now, RTC_WAKE_DELAY_S, &alarm) != 0) {
        LOGE("calculate RTC alarm failed");
        return -1;
    }

    ret = lisa_rtc_set_alarm(rtc, RTC_ALARM_ID, &alarm);
    if (ret != LISA_DEVICE_OK) {
        LOGE("set RTC alarm failed: %d", ret);
        return -1;
    }

    ret = lisa_rtc_enable_alarm(rtc, RTC_ALARM_ID, true);
    if (ret != LISA_DEVICE_OK) {
        LOGE("enable RTC alarm failed: %d", ret);
        return -1;
    }

    ret = lisa_rtc_configure_wakeup(rtc, RTC_ALARM_ID);
    if (ret != LISA_DEVICE_OK) {
        LOGE("configure RTC wakeup failed: %d", ret);
        return -1;
    }

    ret = lisa_device_wakeup_enable(rtc, true);
    if (ret != LISA_DEVICE_OK) {
        LOGE("enable RTC wakeup failed: %d", ret);
        return -1;
    }

    LOGI("RTC alarm wakeup enabled: delay=%u s target=20%02u-%02u-%02u %02u:%02u:%02u",
         RTC_WAKE_DELAY_S, alarm.year, alarm.month, alarm.day,
         alarm.hour, alarm.minute, alarm.second);
    return 0;
}

int main(int argc, char **argv)
{
    lisa_pm_wakeup_cause_t cause;
    int ret;

    (void)argc;
    (void)argv;

    LOGI("=== lisa_pm deep sleep RTC ===");

    ret = lisa_pm_init();
    if (ret != 0) {
        LOGE("lisa_pm_init failed: %d", ret);
        return -1;
    }

    cause = lisa_pm_get_wakeup_cause();
    LOGI("boot wakeup cause=%s", wakeup_cause_str(cause));
    if (cause != LISA_PM_WAKEUP_UNKNOWN) {
        LOGI("deep sleep RTC wakeup verified");
        while (1) {
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
    }

    if (setup_rtc_wakeup() != 0) {
        return -1;
    }

    LOGI("entering deep sleep MODE2; RTC wakeup expected in %u s", RTC_WAKE_DELAY_S);
    ret = lisa_pm_set_system_policy(LISA_PM_SYSTEM_POLICY_DEEP_SLEEP);
    LOGE("deep sleep entry returned: %d", ret);

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    return 0;
}
