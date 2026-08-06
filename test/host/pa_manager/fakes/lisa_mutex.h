#ifndef FAKE_LISA_MUTEX_H
#define FAKE_LISA_MUTEX_H

#include <pthread.h>
#include <stdint.h>

#include "lisa_err.h"

#define LISA_OS_WAIT_FOREVER (-1)

typedef struct {
    pthread_mutex_t native;
} lisa_mutex_t;

lisa_mutex_t *lisa_mutex_create(void);
lisa_err_t lisa_mutex_lock(lisa_mutex_t *mutex, int32_t block_time);
lisa_err_t lisa_mutex_unlock(lisa_mutex_t *mutex);
lisa_err_t lisa_mutex_delete(lisa_mutex_t *mutex);

#endif
