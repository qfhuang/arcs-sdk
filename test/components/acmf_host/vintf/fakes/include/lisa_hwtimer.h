#ifndef VINTF_HOST_LISA_HWTIMER_H
#define VINTF_HOST_LISA_HWTIMER_H

#include "lisa_device.h"
#include <stdint.h>

typedef enum {
    LISA_HWTIMER_MODE_ONESHOT = 0,
    LISA_HWTIMER_MODE_PERIODIC = 1,
} lisa_hwtimer_mode_t;

typedef void (*lisa_hwtimer_callback_t)(void *user_data);

int lisa_hwtimer_set_callback(lisa_device_t *dev, uint8_t channel,
                              lisa_hwtimer_callback_t callback,
                              void *user_data);
int lisa_hwtimer_set_frequency(lisa_device_t *dev, uint8_t channel,
                               uint32_t frequency);
int lisa_hwtimer_start(lisa_device_t *dev, uint8_t channel, uint32_t count,
                       lisa_hwtimer_mode_t mode);
int lisa_hwtimer_stop(lisa_device_t *dev, uint8_t channel);

#endif
