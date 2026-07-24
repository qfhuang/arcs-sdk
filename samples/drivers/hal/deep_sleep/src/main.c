/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file main.c
 * @brief PMU deep sleep sample based on the sleep_test shell commands.
 *
 * The sample keeps the sleep_test command semantics while using the SDK
 * drivers directly: RTC alarm or GPIOB_00..GPIOB_09 wakes MODE2/MODE3 deep
 * sleep, and the CP core starts the PMU sleep sequence.
 */

#define LOG_TAG "pmu_deep_sleep"
#include <lisa_log.h>

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "FreeRTOS.h"
#include "PowerManager.h"
#include "IOMuxManager.h"
#include "lisa_device.h"
#include "lisa_gpio.h"
#include "lisa_rtc.h"
#include "lisa_shell.h"
#include "shell.h"
#include "task.h"

#define RTC_DEVICE              "rtc0"
#define GPIO_DEVICE             "gpiob"
#define DEFAULT_DELAY_S        10
#define DEFAULT_MODE           2
#define GPIO_WAKEUP_FUN_SEL    1U

static const char *wakeup_source_to_string(pmu_wakeupsrc_t source)
{
    switch (source) {
    case PMU_WAKEUP_TIMER:    return "TIMER";
    case PMU_WAKEUP_IWDT:     return "IWDT";
    case PMU_WAKEUP_KEY0:     return "KEY0";
    case PMU_WAKEUP_KEY1:     return "KEY1";
    case PMU_WAKEUP_RTC:      return "RTC";
    case PMU_WAKEUP_BT:       return "BT";
    case PMU_WAKEUP_WIFI:     return "WIFI";
    case PMU_WAKEUP_GPIOB_00: return "GPIOB_00";
    case PMU_WAKEUP_GPIOB_01: return "GPIOB_01";
    case PMU_WAKEUP_GPIOB_02: return "GPIOB_02";
    case PMU_WAKEUP_GPIOB_03: return "GPIOB_03";
    case PMU_WAKEUP_GPIOB_04: return "GPIOB_04";
    case PMU_WAKEUP_GPIOB_05: return "GPIOB_05";
    case PMU_WAKEUP_GPIOB_06: return "GPIOB_06";
    case PMU_WAKEUP_GPIOB_07: return "GPIOB_07";
    case PMU_WAKEUP_GPIOB_08: return "GPIOB_08";
    case PMU_WAKEUP_GPIOB_09: return "GPIOB_09";
    case PMU_WAKEUP_NONE:     return "NONE";
    default:                  return "UNKNOWN";
    }
}

static int parse_int_range(const char *value, int min, int max, int *out)
{
    char *end = NULL;
    long parsed;

    if (value == NULL || value[0] == '\0' || out == NULL) {
        return -1;
    }

    errno = 0;
    parsed = strtol(value, &end, 10);
    if (errno == ERANGE || end == value || *end != '\0' ||
        parsed < min || parsed > max) {
        return -1;
    }

    *out = (int)parsed;
    return 0;
}

static int parse_sleep_mode(const char *value, int *mode)
{
    return parse_int_range(value, 2, 3, mode);
}

static int parse_gpio_polarity(const char *value, uint8_t *polarity)
{
    if (value == NULL || polarity == NULL) {
        return -1;
    }

    if (strcmp(value, "high") == 0 || strcmp(value, "h") == 0) {
        *polarity = 0U;
        return 0;
    }

    if (strcmp(value, "low") == 0 || strcmp(value, "l") == 0) {
        *polarity = 1U;
        return 0;
    }

    return -1;
}

static bool gpio_level_is_active(int level, uint8_t polarity)
{
    return polarity ? (level == LISA_GPIO_LOW) : (level == LISA_GPIO_HIGH);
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

    if (now == NULL || alarm == NULL || now->month < 1U || now->month > 12U ||
        now->day < 1U || now->day > days_in_month(now->year, now->month)) {
        return -1;
    }

    seconds = (uint32_t)now->hour * 3600U +
              (uint32_t)now->minute * 60U + now->second + delay_s;
    days_to_add = seconds / 86400U;

    alarm->year = now->year;
    alarm->month = now->month;
    alarm->day = now->day;
    alarm->weekday = LISA_RTC_ALARM_IGNORE_WEEKDAY;
    alarm->hour = (uint8_t)((seconds % 86400U) / 3600U);
    alarm->minute = (uint8_t)((seconds % 3600U) / 60U);
    alarm->second = (uint8_t)(seconds % 60U);

    while (days_to_add > 0U) {
        uint8_t month_days = days_in_month(alarm->year, alarm->month);
        uint32_t days_left_in_month = month_days - alarm->day + 1U;

        if (days_to_add < days_left_in_month) {
            alarm->day = (uint8_t)(alarm->day + days_to_add);
            days_to_add = 0U;
            continue;
        }

        days_to_add -= days_left_in_month;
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

static int set_default_rtc_time(void)
{
    lisa_device_t *rtc = lisa_device_get(RTC_DEVICE);
    const lisa_rtc_time_t default_time = {
        .year = 0U,
        .month = 1U,
        .day = 1U,
        .weekday = LISA_RTC_WEEKDAY_SATURDAY,
        .hour = 0U,
        .minute = 0U,
        .second = 0U,
    };
    int ret;

    if (!lisa_device_ready(rtc)) {
        LOGE("%s not ready", RTC_DEVICE);
        return -1;
    }

    ret = lisa_rtc_enable_alarm(rtc, 0U, false);
    if (ret != LISA_DEVICE_OK) {
        LOGE("disable RTC alarm failed (%d)", ret);
        return -1;
    }

    ret = lisa_rtc_set_time(rtc, &default_time);
    if (ret != LISA_DEVICE_OK) {
        LOGE("set default RTC time failed (%d)", ret);
        return -1;
    }

    LOGI("RTC default time: 2000-01-01 00:00:00");
    return 0;
}

static void reset_wakeup_state(void)
{
    static const pmu_wakeupsrc_t sources[] = {
        PMU_WAKEUP_TIMER,
        PMU_WAKEUP_IWDT,
        PMU_WAKEUP_KEY0,
        PMU_WAKEUP_KEY1,
        PMU_WAKEUP_RTC,
        PMU_WAKEUP_BT,
        PMU_WAKEUP_WIFI,
    };

    for (size_t i = 0U; i < sizeof(sources) / sizeof(sources[0]); ++i) {
        HAL_PMU_DisableWakeUpSrc(sources[i]);
    }
    for (pmu_wakeupsrc_t source = PMU_WAKEUP_GPIOB_00;
         source <= PMU_WAKEUP_GPIOB_09; ++source) {
        HAL_PMU_DisableWakeUpSrc(source);
    }

    HAL_PMU_ClearWakeUpCause();
}

static int configure_rtc_wakeup(Shell *shell, int delay_s)
{
    lisa_device_t *rtc = lisa_device_get(RTC_DEVICE);
    lisa_rtc_time_t now;
    lisa_rtc_alarm_t alarm;
    int ret;

    if (!lisa_device_ready(rtc)) {
        shellPrint(shell, "Error: %s not ready\r\n", RTC_DEVICE);
        return -1;
    }

    ret = lisa_rtc_get_time(rtc, &now);
    if (ret != LISA_DEVICE_OK) {
        shellPrint(shell, "Error: get time failed (%d)\r\n", ret);
        return -1;
    }

    shellPrint(shell, "Current: 20%02u-%02u-%02u %02u:%02u:%02u\r\n",
               now.year, now.month, now.day,
               now.hour, now.minute, now.second);

    if (make_alarm_after_seconds(&now, (uint32_t)delay_s, &alarm) != 0) {
        shellPrint(shell, "Error: alarm time overflows RTC range\r\n");
        return -1;
    }

    ret = lisa_rtc_set_alarm(rtc, 0U, &alarm);
    if (ret != LISA_DEVICE_OK) {
        shellPrint(shell, "Error: set alarm failed (%d)\r\n", ret);
        return -1;
    }

    ret = lisa_rtc_enable_alarm(rtc, 0U, true);
    if (ret != LISA_DEVICE_OK) {
        shellPrint(shell, "Error: enable alarm failed (%d)\r\n", ret);
        return -1;
    }

    HAL_PMU_EnableWakeUpSrc(PMU_WAKEUP_RTC);
    shellPrint(shell, "Alarm: 20%02u-%02u-%02u %02u:%02u:%02u (+%ds)\r\n",
               alarm.year, alarm.month, alarm.day,
               alarm.hour, alarm.minute, alarm.second, delay_s);
    return 0;
}

static int configure_gpio_wakeup(Shell *shell, int pin, uint8_t polarity)
{
    lisa_device_t *gpio = lisa_device_get(GPIO_DEVICE);
    pmu_wakeupsrc_t source = (pmu_wakeupsrc_t)(PMU_WAKEUP_GPIOB_00 + pin);
    lisa_gpio_flags_t flags = polarity ?
        (LISA_GPIO_INPUT | LISA_GPIO_PULL_UP) :
        (LISA_GPIO_INPUT | LISA_GPIO_PULL_DOWN);
    int level;
    int ret;

    if (!lisa_device_ready(gpio)) {
        shellPrint(shell, "Error: %s not ready\r\n", GPIO_DEVICE);
        return -1;
    }

    ret = IOMuxManager_PinConfigure(CSK_IOMUX_PAD_B, (uint8_t)pin,
                                    CSK_IOMUX_FUNC_DEFAULT);
    if (ret != 0) {
        shellPrint(shell, "Error: configure GPIOB_%02d mux failed (%d)\r\n",
                   pin, ret);
        return -1;
    }

    ret = lisa_gpio_configure(gpio, (uint32_t)pin, flags);
    if (ret != LISA_DEVICE_OK) {
        shellPrint(shell, "Error: configure GPIOB_%02d input failed (%d)\r\n",
                   pin, ret);
        return -1;
    }

    level = lisa_gpio_read_pin(gpio, (uint32_t)pin);
    if (level < 0) {
        shellPrint(shell, "Error: read GPIOB_%02d failed (%d)\r\n", pin, level);
        return -1;
    }
    if (gpio_level_is_active(level, polarity)) {
        shellPrint(shell,
                   "Error: GPIOB_%02d is already active-%s, release it first\r\n",
                   pin, polarity ? "low" : "high");
        return -1;
    }

    HAL_PMU_GPIOPolaritySelect((pmu_gpio_src_t)source, polarity);
    ret = AON_IOMuxManager_PinConfigure(CSK_IOMUX_PAD_B, (uint8_t)pin,
                                         GPIO_WAKEUP_FUN_SEL);
    if (ret != 0) {
        shellPrint(shell, "Error: configure GPIOB_%02d wake mux failed (%d)\r\n",
                   pin, ret);
        return -1;
    }

    HAL_PMU_EnableWakeUpSrc(source);
    shellPrint(shell, "GPIOB_%02d wakeup: active-%s\r\n",
               pin, polarity ? "low" : "high");
    return 0;
}

static int enter_sleep_mode(int mode)
{
    pmu_sleepmode_t sleep_mode = (mode == 2) ?
        PMU_SLEEPMODE_MODE2 : PMU_SLEEPMODE_MODE3;

#if CONFIG_ARCS_AP_CORE
    HAL_PMU_PreConfigSleepTrigger(PMU_SLEEP_CMD_BY_AP);
#else
    HAL_PMU_PreConfigSleepTrigger(PMU_SLEEP_CMD_BY_CP);
#endif

    LOGI("Entering deep sleep MODE%d (WFI)", mode);
    HAL_PMU_EnterDeepSleepMode(sleep_mode, PMU_DEEPSLEEPENTRY_WFI);
    LOGE("Deep sleep entry returned unexpectedly");
    return -1;
}

static int shell_sleep_test(int argc, char **argv)
{
    Shell *shell = shellGetCurrent();
    int delay_s = DEFAULT_DELAY_S;
    int mode = DEFAULT_MODE;

    if (argc >= 2 && parse_int_range(argv[1], 1, 3600, &delay_s) != 0) {
        shellPrint(shell, "Error: delay must be 1~3600s\r\n");
        return -1;
    }
    if (argc >= 3 && parse_sleep_mode(argv[2], &mode) != 0) {
        shellPrint(shell, "Error: mode must be 2 or 3\r\n");
        return -1;
    }

    reset_wakeup_state();
    if (set_default_rtc_time() != 0) {
        return -1;
    }
    if (configure_rtc_wakeup(shell, delay_s) != 0) {
        return -1;
    }

    shellPrint(shell, "Entering deep sleep MODE%d, expect RTC wakeup in %ds...\r\n",
               mode, delay_s);
    return enter_sleep_mode(mode);
}

static int shell_sleep_gpio_test(int argc, char **argv)
{
    Shell *shell = shellGetCurrent();
    int pin;
    int mode = DEFAULT_MODE;
    uint8_t polarity;

    if (argc < 3) {
        shellPrint(shell,
                   "Usage: sleep_gpio_test <gpio_b_pin> <high|low> [mode]\r\n");
        return -1;
    }
    if (parse_int_range(argv[1], 0, 9, &pin) != 0) {
        shellPrint(shell, "Error: gpio_b_pin must be 0~9\r\n");
        return -1;
    }
    if (parse_gpio_polarity(argv[2], &polarity) != 0) {
        shellPrint(shell, "Error: polarity must be high or low\r\n");
        return -1;
    }
    if (argc >= 4 && parse_sleep_mode(argv[3], &mode) != 0) {
        shellPrint(shell, "Error: mode must be 2 or 3\r\n");
        return -1;
    }

    reset_wakeup_state();
    if (configure_gpio_wakeup(shell, pin, polarity) != 0) {
        return -1;
    }

    shellPrint(shell, "Entering deep sleep MODE%d, expect GPIOB_%02d wakeup...\r\n",
               mode, pin);
    return enter_sleep_mode(mode);
}

static int shell_sleep_no_wakeup_test(int argc, char **argv)
{
    Shell *shell = shellGetCurrent();
    int mode = DEFAULT_MODE;

    if (argc >= 2 && parse_sleep_mode(argv[1], &mode) != 0) {
        shellPrint(shell, "Error: mode must be 2 or 3\r\n");
        return -1;
    }

    reset_wakeup_state();
    shellPrint(shell,
               "Entering deep sleep MODE%d without wakeup source; "
               "external chip reset required...\r\n",
               mode);
    return enter_sleep_mode(mode);
}

SHELL_EXPORT_CMD(SHELL_CMD_PERMISSION(0) | SHELL_CMD_TYPE(SHELL_TYPE_CMD_MAIN) |
                 SHELL_CMD_DISABLE_RETURN,
                 sleep_test, shell_sleep_test,
                 "RTC wakeup deep sleep test [delay_s] [mode(2|3)]");

SHELL_EXPORT_CMD(SHELL_CMD_PERMISSION(0) | SHELL_CMD_TYPE(SHELL_TYPE_CMD_MAIN) |
                 SHELL_CMD_DISABLE_RETURN,
                 sleep_gpio_test, shell_sleep_gpio_test,
                 "GPIOB wakeup deep sleep test <gpio_b_pin> <high|low> [mode(2|3)]");

SHELL_EXPORT_CMD(SHELL_CMD_PERMISSION(0) | SHELL_CMD_TYPE(SHELL_TYPE_CMD_MAIN) |
                 SHELL_CMD_DISABLE_RETURN,
                 sleep_no_wakeup_test, shell_sleep_no_wakeup_test,
                 "Deep sleep without wakeup source [mode(2|3)]");

int main(int argc, char **argv)
{
    pmu_wakeupsrc_t wakeup_cause;
    pmu_rstsrc_t reset_cause;

    (void)argc;
    (void)argv;

    wakeup_cause = HAL_PMU_GetWakeUpCause();
    reset_cause = HAL_PMU_GetSysResetCause();
    LOGI("=== PMU deep sleep sample ===");
    LOGI("Wakeup cause: %s (%d), reset cause: %d",
         wakeup_source_to_string(wakeup_cause), (int)wakeup_cause,
         (int)reset_cause);
    HAL_PMU_ClearWakeUpCause();
    HAL_PMU_ClearSysResetCause();

    if (lisa_shell_init() != 0) {
        LOGE("lisa_shell_init failed");
        return -1;
    }

    LOGI("Commands: sleep_test [delay_s] [mode(2|3)]");
    LOGI("          sleep_gpio_test <gpio_b_pin> <high|low> [mode(2|3)]");
    LOGI("          sleep_no_wakeup_test [mode(2|3)]");

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }

    return 0;
}
