#ifndef __LISA_OS_MUTEX__
#define __LISA_OS_MUTEX__

#include <stdint.h>

#ifndef FAKE_LISA_ERR_T_DEFINED
#define FAKE_LISA_ERR_T_DEFINED
typedef int32_t lisa_err_t;
#define LISA_OK ((int32_t)0)
#define LISA_FAIL ((int32_t)-1)
#endif

typedef void *lisa_mutexhandle_t;

typedef struct {
    void *handle;
} lisa_mutex_t;

lisa_mutex_t *lisa_mutex_create(void);
lisa_err_t lisa_mutex_lock(lisa_mutex_t *mutex, int32_t block_time);
lisa_err_t lisa_mutex_unlock(lisa_mutex_t *mutex);
lisa_err_t lisa_mutex_delete(lisa_mutex_t *mutex);

#endif
