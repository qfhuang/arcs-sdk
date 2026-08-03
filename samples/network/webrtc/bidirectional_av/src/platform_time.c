/*
 * Copyright (c) 2025, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "platform_time.h"

#include <stdbool.h>
#include <stdint.h>

#include "lisa_time.h"
#include "mbedtls/platform_time.h"

static volatile bool wall_clock_set;
static uint64_t wall_clock_epoch_ms;
static uint64_t wall_clock_tick_ms;

void webrtc_platform_time_set(uint64_t seconds, uint32_t nanoseconds)
{
    wall_clock_epoch_ms = seconds * 1000ULL + nanoseconds / 1000000U;
    wall_clock_tick_ms = lisa_os_get_tick_ms();
    wall_clock_set = true;
}

/* Strong override for modules/mbedtls/port/time/ls_timer.c. */
mbedtls_time_t ls_time(mbedtls_time_t *timer)
{
    mbedtls_time_t current_time;

    if (!wall_clock_set) {
        current_time = 0;
    } else {
        uint64_t milliseconds = wall_clock_epoch_ms +
                                (lisa_os_get_tick_ms() - wall_clock_tick_ms);

        current_time = (mbedtls_time_t)(milliseconds / 1000ULL);
    }
    if (timer != NULL) {
        *timer = current_time;
    }
    return current_time;
}
