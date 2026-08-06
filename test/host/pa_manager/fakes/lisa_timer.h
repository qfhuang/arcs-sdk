#ifndef FAKE_LISA_TIMER_H
#define FAKE_LISA_TIMER_H

#include <stdbool.h>
#include <stdint.h>

#include "lisa_err.h"

struct lisa_timer;
typedef void (*lisa_timercb_t)(struct lisa_timer *timer);

typedef struct lisa_timer {
    lisa_timercb_t cb;
    void *arg;
    uint32_t period_ms;
    bool active;
} lisa_timer_t;

lisa_timer_t *lisa_timer_create(uint32_t period_ms, lisa_timercb_t cb, void *arg);
lisa_err_t lisa_timer_delete(lisa_timer_t *timer);
lisa_err_t lisa_timer_start(lisa_timer_t *timer);
lisa_err_t lisa_timer_stop(lisa_timer_t *timer);
lisa_err_t lisa_timer_change_period(lisa_timer_t *timer, uint32_t period_ms);
bool lisa_timer_isactive(lisa_timer_t *timer);

#endif
