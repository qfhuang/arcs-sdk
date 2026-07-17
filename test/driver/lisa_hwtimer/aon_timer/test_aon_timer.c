/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdbool.h>
#include <stdint.h>

#include "FreeRTOS.h"
#include "task.h"
#include "lisa_device.h"
#include "lisa_hwtimer.h"
#include "unity.h"

#define AON_TIMER_DEVICE_NAME "aon_timer"
#define AON_TIMER_CHANNEL     0U
#define TEST_PERIOD_MS        50U
#define TEST_TIMEOUT_MS       1000U

static lisa_device_t *g_timer;
static lisa_hwtimer_capabilities_t g_caps;
static volatile uint32_t g_callback_count;

static void timer_callback(void *user_data)
{
    volatile uint32_t *count = (volatile uint32_t *)user_data;

    (*count)++;
}

static bool wait_for_callback_count(uint32_t expected, uint32_t timeout_ms)
{
    uint32_t elapsed_ms = 0;

    while (elapsed_ms < timeout_ms) {
        if (g_callback_count >= expected) {
            return true;
        }
        vTaskDelay(pdMS_TO_TICKS(1));
        elapsed_ms++;
    }
    return false;
}

static uint32_t count_for_ms(uint32_t milliseconds)
{
    return (uint32_t)(((uint64_t)g_caps.max_freq_hz * milliseconds) / 1000U);
}

void setUp(void)
{
    g_timer = lisa_device_get(AON_TIMER_DEVICE_NAME);
    g_callback_count = 0;
    if (lisa_device_ready(g_timer)) {
        (void)lisa_hwtimer_get_capabilities(g_timer, &g_caps);
    }
}

void tearDown(void)
{
    if (lisa_device_ready(g_timer)) {
        (void)lisa_hwtimer_stop(g_timer, AON_TIMER_CHANNEL);
        (void)lisa_hwtimer_set_callback(g_timer, AON_TIMER_CHANNEL, NULL, NULL);
    }
}

static void test_aon_timer_capabilities(void)
{
    TEST_ASSERT_TRUE(lisa_device_ready(g_timer));
    TEST_ASSERT_EQUAL_INT(LISA_DEVICE_OK,
                          lisa_hwtimer_get_capabilities(g_timer, &g_caps));
    TEST_ASSERT_EQUAL_UINT8(1U, g_caps.channel_count);
    TEST_ASSERT_EQUAL_UINT32(1U, g_caps.min_count);
    TEST_ASSERT_EQUAL_UINT32(0xFFFFFFU, g_caps.max_count);
    TEST_ASSERT_EQUAL_UINT32(g_caps.min_freq_hz, g_caps.max_freq_hz);
    TEST_ASSERT_GREATER_THAN_UINT32(0U, g_caps.max_freq_hz);
    TEST_ASSERT_TRUE(g_caps.support_oneshot);
    TEST_ASSERT_TRUE(g_caps.support_periodic);
}

static void test_aon_timer_rejects_invalid_inputs(void)
{
    TEST_ASSERT_TRUE(lisa_device_ready(g_timer));
    TEST_ASSERT_EQUAL_INT(LISA_DEVICE_ERR_RANGE,
                          lisa_hwtimer_set_frequency(g_timer, 1U, g_caps.max_freq_hz));
    TEST_ASSERT_EQUAL_INT(LISA_DEVICE_ERR_RANGE,
                          lisa_hwtimer_set_frequency(g_timer, AON_TIMER_CHANNEL,
                                                     g_caps.max_freq_hz + 1U));
    TEST_ASSERT_EQUAL_INT(LISA_DEVICE_ERR_INVALID,
                          lisa_hwtimer_start(g_timer, AON_TIMER_CHANNEL,
                                             count_for_ms(TEST_PERIOD_MS),
                                             LISA_HWTIMER_MODE_ONESHOT));

    TEST_ASSERT_EQUAL_INT(LISA_DEVICE_OK,
                          lisa_hwtimer_set_callback(g_timer, AON_TIMER_CHANNEL,
                                                    timer_callback,
                                                    (void *)&g_callback_count));
    TEST_ASSERT_EQUAL_INT(LISA_DEVICE_ERR_RANGE,
                          lisa_hwtimer_start(g_timer, 1U, 1U,
                                             LISA_HWTIMER_MODE_ONESHOT));
    TEST_ASSERT_EQUAL_INT(LISA_DEVICE_ERR_RANGE,
                          lisa_hwtimer_start(g_timer, AON_TIMER_CHANNEL, 0U,
                                             LISA_HWTIMER_MODE_ONESHOT));
    TEST_ASSERT_EQUAL_INT(LISA_DEVICE_ERR_RANGE,
                          lisa_hwtimer_start(g_timer, AON_TIMER_CHANNEL,
                                             g_caps.max_count + 1U,
                                             LISA_HWTIMER_MODE_ONESHOT));
    TEST_ASSERT_EQUAL_INT(LISA_DEVICE_ERR_INVALID,
                          lisa_hwtimer_get_value(g_timer, AON_TIMER_CHANNEL, NULL));
}

static void test_aon_timer_oneshot_fires_once(void)
{
    TEST_ASSERT_EQUAL_INT(LISA_DEVICE_OK,
                          lisa_hwtimer_set_callback(g_timer, AON_TIMER_CHANNEL,
                                                    timer_callback,
                                                    (void *)&g_callback_count));
    TEST_ASSERT_EQUAL_INT(LISA_DEVICE_OK,
                          lisa_hwtimer_start(g_timer, AON_TIMER_CHANNEL,
                                             count_for_ms(TEST_PERIOD_MS),
                                             LISA_HWTIMER_MODE_ONESHOT));
    TEST_ASSERT_TRUE_MESSAGE(wait_for_callback_count(1U, TEST_TIMEOUT_MS),
                             "oneshot callback timed out");

    vTaskDelay(pdMS_TO_TICKS(TEST_PERIOD_MS * 3U));
    TEST_ASSERT_EQUAL_UINT32(1U, g_callback_count);
}

static void test_aon_timer_periodic_stops_callbacks(void)
{
    uint32_t stopped_count;

    TEST_ASSERT_EQUAL_INT(LISA_DEVICE_OK,
                          lisa_hwtimer_set_callback(g_timer, AON_TIMER_CHANNEL,
                                                    timer_callback,
                                                    (void *)&g_callback_count));
    TEST_ASSERT_EQUAL_INT(LISA_DEVICE_OK,
                          lisa_hwtimer_start(g_timer, AON_TIMER_CHANNEL,
                                             count_for_ms(TEST_PERIOD_MS),
                                             LISA_HWTIMER_MODE_PERIODIC));
    TEST_ASSERT_TRUE_MESSAGE(wait_for_callback_count(3U, TEST_TIMEOUT_MS),
                             "periodic callbacks timed out");

    TEST_ASSERT_EQUAL_INT(LISA_DEVICE_OK,
                          lisa_hwtimer_stop(g_timer, AON_TIMER_CHANNEL));
    stopped_count = g_callback_count;
    vTaskDelay(pdMS_TO_TICKS(TEST_PERIOD_MS * 3U));
    TEST_ASSERT_EQUAL_UINT32(stopped_count, g_callback_count);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_aon_timer_capabilities);
    RUN_TEST(test_aon_timer_rejects_invalid_inputs);
    RUN_TEST(test_aon_timer_oneshot_fires_once);
    RUN_TEST(test_aon_timer_periodic_stops_callbacks);
    return UNITY_END();
}
