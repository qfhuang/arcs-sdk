#ifndef __LISA_OS_THREAD__
#define __LISA_OS_THREAD__

#include <stdint.h>

#ifndef FAKE_LISA_ERR_T_DEFINED
#define FAKE_LISA_ERR_T_DEFINED
typedef int32_t lisa_err_t;
#define LISA_OK ((int32_t)0)
#define LISA_FAIL ((int32_t)-1)
#endif

typedef void *lisa_threadhandle_t;

typedef struct LisaThreadArg {
    void (*fn)(void *);
    void *arg;
} LisaThreadArg;

typedef struct {
    lisa_threadhandle_t handle;
} lisa_thread_t;

typedef struct {
    uint8_t *name;
    uint32_t stack_size;
    uint32_t priority;
} lisa_thread_attr_t;

lisa_thread_t *lisa_thread_create(const lisa_thread_attr_t *attr,
                                  void (*entry)(void *), void *arg);
lisa_thread_t *lisa_thread_create_bymem(const lisa_thread_attr_t *attr,
                                        void *task_mem,
                                        void (*entry)(void *), void *arg);
lisa_err_t lisa_thread_set_priority(lisa_thread_t *thread, uint8_t priority);
lisa_err_t lisa_thread_delete(lisa_thread_t *thread);
lisa_err_t lisa_thread_delay(uint32_t ticks);
lisa_err_t lisa_thread_mdelay(uint32_t ms);
lisa_err_t lisa_thread_yield(void);
char *lisa_thread_cur_thread_name(void);

#endif
