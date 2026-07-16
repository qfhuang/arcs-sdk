#ifndef __LISA_OS_SEMAPHORE__
#define __LISA_OS_SEMAPHORE__

#include <stdint.h>

#ifndef FAKE_LISA_ERR_T_DEFINED
#define FAKE_LISA_ERR_T_DEFINED
typedef int32_t lisa_err_t;
#define LISA_OK ((int32_t)0)
#define LISA_FAIL ((int32_t)-1)
#endif

typedef void *lisa_semaphorehandle_t;

typedef struct {
    lisa_semaphorehandle_t handle;
} lisa_semaphore_t;

lisa_semaphore_t *lisa_semaphore_create(uint32_t count);
lisa_err_t lisa_semaphore_take(lisa_semaphore_t *sem, int32_t block_time);
lisa_err_t lisa_semaphore_give(lisa_semaphore_t *sem);
lisa_err_t lisa_semaphore_delete(lisa_semaphore_t *sem);
lisa_err_t lisa_semaphore_clear(lisa_semaphore_t *sem);

#endif
