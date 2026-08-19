#include "fake_runtime.h"

#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "lisa_mem.h"
#include "lisa_mutex.h"
#include "lisa_semaphore.h"
#include "lisa_time.h"
#include "lisa_thread.h"

#define FAKE_WAIT_FOREVER_WATCHDOG_MS 5000U
#define FAKE_THREAD_CANCEL_WATCHDOG_MS 1000U
#define FAKE_THREAD_NAME_MAX 64

typedef struct {
    pthread_mutex_t mutex;
} fake_mutex_backend_t;

typedef struct {
    pthread_mutex_t mutex;
    pthread_cond_t cond;
    clockid_t clock_id;
    bool available;
    bool deleting;
    size_t waiters;
} fake_semaphore_backend_t;

typedef struct {
    pthread_t thread;
    pthread_mutex_t state_mutex;
    pthread_cond_t finished_cond;
    clockid_t clock_id;
    bool finished;
    void (*entry)(void *);
    void *arg;
    char name[FAKE_THREAD_NAME_MAX];
} fake_thread_backend_t;

static _Thread_local char s_current_thread_name[FAKE_THREAD_NAME_MAX] = "host";

uint64_t lisa_os_get_tick_ms(void)
{
    struct timespec now;

    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
        abort();
    }
    return ((uint64_t)now.tv_sec * 1000U) + ((uint64_t)now.tv_nsec / 1000000U);
}

static bool make_deadline(clockid_t clock_id, struct timespec *deadline,
                          uint32_t timeout_ms)
{
    if (clock_gettime(clock_id, deadline) != 0) {
        return false;
    }
    deadline->tv_sec += (time_t)(timeout_ms / 1000U);
    deadline->tv_nsec += (long)(timeout_ms % 1000U) * 1000000L;
    if (deadline->tv_nsec >= 1000000000L) {
        deadline->tv_sec++;
        deadline->tv_nsec -= 1000000000L;
    }
    return true;
}

static bool deadline_reached(clockid_t clock_id,
                             const struct timespec *deadline, bool *reached)
{
    struct timespec now;

    if (clock_gettime(clock_id, &now) != 0) {
        return false;
    }
    *reached = now.tv_sec > deadline->tv_sec ||
               (now.tv_sec == deadline->tv_sec &&
                now.tv_nsec >= deadline->tv_nsec);
    return true;
}

static int init_condition(pthread_cond_t *cond, clockid_t *clock_id)
{
    pthread_condattr_t attr;
    int ret;

    ret = pthread_condattr_init(&attr);
    if (ret != 0) {
        return ret;
    }

    *clock_id = CLOCK_REALTIME;
#if defined(CLOCK_MONOTONIC) && !defined(__APPLE__)
    if (pthread_condattr_setclock(&attr, CLOCK_MONOTONIC) == 0) {
        *clock_id = CLOCK_MONOTONIC;
    }
#endif

    ret = pthread_cond_init(cond, &attr);
    pthread_condattr_destroy(&attr);
    return ret;
}

static bool sleep_one_millisecond(void)
{
    struct timespec delay = {
        .tv_sec = 0,
        .tv_nsec = 1000000L,
    };

    while (nanosleep(&delay, &delay) != 0) {
        if (errno != EINTR) {
            return false;
        }
    }
    return true;
}

void *lisa_mem_alloc(uint32_t size)
{
    void *ptr;

    if (size == 0 || fake_runtime_allocation_should_fail()) {
        return NULL;
    }
    ptr = malloc(size);
    if (ptr != NULL && !fake_runtime_track_allocation(ptr)) {
        free(ptr);
        ptr = NULL;
    }
    return ptr;
}

void *lisa_mem_align_alloc(uint32_t align, uint32_t size)
{
    void *ptr = NULL;

    if (size == 0 || align < sizeof(void *) || (align & (align - 1U)) != 0 ||
        fake_runtime_allocation_should_fail()) {
        return NULL;
    }
    if (posix_memalign(&ptr, align, size) != 0) {
        return NULL;
    }
    if (!fake_runtime_track_allocation(ptr)) {
        free(ptr);
        return NULL;
    }
    return ptr;
}

void *lisa_mem_realloc(void *ptr, uint32_t size)
{
    void *new_ptr;
    size_t allocation_slot;

    if (ptr == NULL) {
        return lisa_mem_alloc(size);
    }
    if (!fake_runtime_is_allocation_tracked(ptr)) {
        return NULL;
    }
    if (size == 0) {
        lisa_mem_free(ptr);
        return NULL;
    }
    if (fake_runtime_allocation_should_fail()) {
        return NULL;
    }
    if (!fake_runtime_reserve_reallocation(ptr, &allocation_slot)) {
        return NULL;
    }

    new_ptr = realloc(ptr, size);
    if (new_ptr == NULL) {
        if (!fake_runtime_finish_reallocation(allocation_slot, ptr)) {
            abort();
        }
        return NULL;
    }
    if (!fake_runtime_finish_reallocation(allocation_slot, new_ptr)) {
        abort();
    }
    return new_ptr;
}

void *lisa_mem_calloc(uint32_t count, uint32_t size)
{
    void *ptr;

    if (count == 0 || size == 0 || (size_t)count > SIZE_MAX / (size_t)size ||
        fake_runtime_allocation_should_fail()) {
        return NULL;
    }
    ptr = calloc(count, size);
    if (ptr != NULL && !fake_runtime_track_allocation(ptr)) {
        free(ptr);
        ptr = NULL;
    }
    return ptr;
}

void lisa_mem_free(void *ptr)
{
    if (ptr == NULL) {
        return;
    }
    if (!fake_runtime_track_free(ptr)) {
        abort();
    }
    free(ptr);
}

void *lisa_mem_sram_alloc(uint32_t size)
{
    return lisa_mem_alloc(size);
}

void *lisa_mem_sram_calloc(uint32_t count, uint32_t size)
{
    return lisa_mem_calloc(count, size);
}

void *lisa_mem_sram_realloc(void *ptr, uint32_t size)
{
    return lisa_mem_realloc(ptr, size);
}

void lisa_mem_sram_free(void *ptr)
{
    lisa_mem_free(ptr);
}

lisa_mutex_t *lisa_mutex_create(void)
{
    lisa_mutex_t *mutex = lisa_mem_calloc(1, sizeof(*mutex));
    fake_mutex_backend_t *backend = NULL;
    pthread_mutexattr_t attr;

    if (mutex == NULL) {
        return NULL;
    }
    backend = lisa_mem_calloc(1, sizeof(*backend));
    if (backend == NULL) {
        lisa_mem_free(mutex);
        return NULL;
    }
    if (pthread_mutexattr_init(&attr) != 0) {
        goto fail;
    }
    if (pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_ERRORCHECK) != 0) {
        pthread_mutexattr_destroy(&attr);
        goto fail;
    }
    if (pthread_mutex_init(&backend->mutex, &attr) != 0) {
        pthread_mutexattr_destroy(&attr);
        goto fail;
    }
    pthread_mutexattr_destroy(&attr);

    mutex->handle = backend;
    fake_runtime_resource_acquire(FAKE_RESOURCE_MUTEX);
    return mutex;

fail:
    lisa_mem_free(backend);
    lisa_mem_free(mutex);
    return NULL;
}

lisa_err_t lisa_mutex_lock(lisa_mutex_t *mutex, int32_t block_time)
{
    fake_mutex_backend_t *backend;
    struct timespec deadline;
    uint32_t timeout_ms;
    bool reached;
#if defined(CLOCK_MONOTONIC)
    const clockid_t clock_id = CLOCK_MONOTONIC;
#else
    const clockid_t clock_id = CLOCK_REALTIME;
#endif

    if (mutex == NULL || mutex->handle == NULL) {
        return LISA_FAIL;
    }
    if (fake_runtime_mutex_lock_should_fail()) {
        return LISA_FAIL;
    }
    backend = mutex->handle;
    timeout_ms = block_time < 0 ? FAKE_WAIT_FOREVER_WATCHDOG_MS :
                                 (uint32_t)block_time;
    if (!make_deadline(clock_id, &deadline, timeout_ms)) {
        return LISA_FAIL;
    }

    for (;;) {
        int ret = pthread_mutex_trylock(&backend->mutex);
        if (ret == 0) {
            return LISA_OK;
        }
        if (ret != EBUSY) {
            return LISA_FAIL;
        }
        if (timeout_ms == 0 ||
            !deadline_reached(clock_id, &deadline, &reached) || reached) {
            return LISA_FAIL;
        }
        if (!sleep_one_millisecond()) {
            return LISA_FAIL;
        }
    }
}

lisa_err_t lisa_mutex_unlock(lisa_mutex_t *mutex)
{
    fake_mutex_backend_t *backend;

    if (mutex == NULL || mutex->handle == NULL) {
        return LISA_FAIL;
    }
    backend = mutex->handle;
    return pthread_mutex_unlock(&backend->mutex) == 0 ? LISA_OK : LISA_FAIL;
}

lisa_err_t lisa_mutex_delete(lisa_mutex_t *mutex)
{
    fake_mutex_backend_t *backend;

    if (mutex == NULL) {
        return LISA_OK;
    }
    if (!fake_runtime_mutex_delete_begin(mutex)) {
        return LISA_FAIL;
    }
    backend = mutex->handle;
    if (backend != NULL && pthread_mutex_destroy(&backend->mutex) != 0) {
        return LISA_FAIL;
    }
    fake_runtime_resource_release(FAKE_RESOURCE_MUTEX);
    lisa_mem_free(backend);
    lisa_mem_free(mutex);
    return LISA_OK;
}

lisa_semaphore_t *lisa_semaphore_create(uint32_t count)
{
    lisa_semaphore_t *sem;
    fake_semaphore_backend_t *backend;

    if (count != 1) {
        return NULL;
    }
    sem = lisa_mem_calloc(1, sizeof(*sem));
    if (sem == NULL) {
        return NULL;
    }
    backend = lisa_mem_calloc(1, sizeof(*backend));
    if (backend == NULL) {
        lisa_mem_free(sem);
        return NULL;
    }
    if (pthread_mutex_init(&backend->mutex, NULL) != 0) {
        lisa_mem_free(backend);
        lisa_mem_free(sem);
        return NULL;
    }
    if (init_condition(&backend->cond, &backend->clock_id) != 0) {
        pthread_mutex_destroy(&backend->mutex);
        lisa_mem_free(backend);
        lisa_mem_free(sem);
        return NULL;
    }

    sem->handle = backend;
    fake_runtime_resource_acquire(FAKE_RESOURCE_SEMAPHORE);
    return sem;
}

static void semaphore_take_cleanup(void *arg)
{
    fake_semaphore_backend_t *backend = arg;

    if (backend->waiters > 0) {
        backend->waiters--;
    }
    pthread_mutex_unlock(&backend->mutex);
}

lisa_err_t lisa_semaphore_take(lisa_semaphore_t *sem, int32_t block_time)
{
    fake_semaphore_backend_t *backend;
    struct timespec deadline;
    uint32_t timeout_ms;
    int ret = 0;
    lisa_err_t result = LISA_FAIL;

    if (sem == NULL || sem->handle == NULL) {
        return LISA_FAIL;
    }
    backend = sem->handle;
    timeout_ms = block_time < 0 ? FAKE_WAIT_FOREVER_WATCHDOG_MS :
                                 (uint32_t)block_time;
    if (!make_deadline(backend->clock_id, &deadline, timeout_ms)) {
        return LISA_FAIL;
    }

    if (pthread_mutex_lock(&backend->mutex) != 0) {
        return LISA_FAIL;
    }
    if (backend->deleting) {
        pthread_mutex_unlock(&backend->mutex);
        return LISA_FAIL;
    }
    backend->waiters++;
    pthread_cleanup_push(semaphore_take_cleanup, backend);
    while (!backend->available && ret == 0) {
        if (timeout_ms == 0) {
            ret = ETIMEDOUT;
            break;
        }
        ret = pthread_cond_timedwait(&backend->cond, &backend->mutex, &deadline);
    }
    if (ret == 0 && backend->available) {
        backend->available = false;
        result = LISA_OK;
    }
    pthread_cleanup_pop(1);
    return result;
}

lisa_err_t lisa_semaphore_give(lisa_semaphore_t *sem)
{
    fake_semaphore_backend_t *backend;
    lisa_err_t result = LISA_OK;

    if (sem == NULL || sem->handle == NULL) {
        return LISA_FAIL;
    }
    backend = sem->handle;
    if (pthread_mutex_lock(&backend->mutex) != 0) {
        return LISA_FAIL;
    }
    if (backend->deleting || backend->available) {
        result = LISA_FAIL;
    } else {
        backend->available = true;
        pthread_cond_signal(&backend->cond);
    }
    pthread_mutex_unlock(&backend->mutex);
    return result;
}

lisa_err_t lisa_semaphore_clear(lisa_semaphore_t *sem)
{
    fake_semaphore_backend_t *backend;

    if (sem == NULL || sem->handle == NULL) {
        return LISA_FAIL;
    }
    backend = sem->handle;
    if (pthread_mutex_lock(&backend->mutex) != 0) {
        return LISA_FAIL;
    }
    if (backend->deleting) {
        pthread_mutex_unlock(&backend->mutex);
        return LISA_FAIL;
    }
    backend->available = false;
    pthread_mutex_unlock(&backend->mutex);
    return LISA_OK;
}

lisa_err_t lisa_semaphore_delete(lisa_semaphore_t *sem)
{
    fake_semaphore_backend_t *backend;

    if (sem == NULL) {
        return LISA_OK;
    }
    backend = sem->handle;
    if (backend == NULL || pthread_mutex_lock(&backend->mutex) != 0) {
        return LISA_FAIL;
    }
    if (backend->deleting || backend->waiters != 0) {
        pthread_mutex_unlock(&backend->mutex);
        return LISA_FAIL;
    }
    backend->deleting = true;
    pthread_mutex_unlock(&backend->mutex);

    if (pthread_cond_destroy(&backend->cond) != 0) {
        if (pthread_mutex_lock(&backend->mutex) == 0) {
            backend->deleting = false;
            pthread_mutex_unlock(&backend->mutex);
        }
        return LISA_FAIL;
    }
    if (pthread_mutex_destroy(&backend->mutex) != 0) {
        abort();
    }
    fake_runtime_resource_release(FAKE_RESOURCE_SEMAPHORE);
    lisa_mem_free(backend);
    lisa_mem_free(sem);
    return LISA_OK;
}

static void mark_thread_finished(void *arg)
{
    fake_thread_backend_t *backend = arg;

    pthread_mutex_lock(&backend->state_mutex);
    backend->finished = true;
    pthread_cond_broadcast(&backend->finished_cond);
    pthread_mutex_unlock(&backend->state_mutex);
}

static void *fake_thread_entry(void *arg)
{
    fake_thread_backend_t *backend = arg;

    memcpy(s_current_thread_name, backend->name, sizeof(s_current_thread_name));
    s_current_thread_name[sizeof(s_current_thread_name) - 1] = '\0';
    pthread_cleanup_push(mark_thread_finished, backend);
    backend->entry(backend->arg);
    pthread_cleanup_pop(1);
    return NULL;
}

static lisa_thread_t *create_thread(const lisa_thread_attr_t *attr,
                                    void (*entry)(void *), void *arg)
{
    lisa_thread_t *thread;
    fake_thread_backend_t *backend;

    if (attr == NULL || attr->stack_size == 0 || entry == NULL) {
        return NULL;
    }
    thread = lisa_mem_calloc(1, sizeof(*thread));
    if (thread == NULL) {
        return NULL;
    }
    backend = lisa_mem_calloc(1, sizeof(*backend));
    if (backend == NULL) {
        lisa_mem_free(thread);
        return NULL;
    }
    if (pthread_mutex_init(&backend->state_mutex, NULL) != 0) {
        goto fail_backend;
    }
    if (init_condition(&backend->finished_cond, &backend->clock_id) != 0) {
        pthread_mutex_destroy(&backend->state_mutex);
        goto fail_backend;
    }

    backend->entry = entry;
    backend->arg = arg;
    if (attr->name != NULL) {
        strncpy(backend->name, (const char *)attr->name,
                sizeof(backend->name) - 1);
    } else {
        strcpy(backend->name, "lisa-host");
    }
    if (pthread_create(&backend->thread, NULL, fake_thread_entry, backend) != 0) {
        pthread_cond_destroy(&backend->finished_cond);
        pthread_mutex_destroy(&backend->state_mutex);
        goto fail_backend;
    }

    thread->handle = backend;
    fake_runtime_resource_acquire(FAKE_RESOURCE_THREAD);
    return thread;

fail_backend:
    lisa_mem_free(backend);
    lisa_mem_free(thread);
    return NULL;
}

lisa_thread_t *lisa_thread_create(const lisa_thread_attr_t *attr,
                                  void (*entry)(void *), void *arg)
{
    return create_thread(attr, entry, arg);
}

lisa_thread_t *lisa_thread_create_bymem(const lisa_thread_attr_t *attr,
                                        void *task_mem,
                                        void (*entry)(void *), void *arg)
{
    if (task_mem == NULL) {
        return NULL;
    }
    return create_thread(attr, entry, arg);
}

lisa_err_t lisa_thread_set_priority(lisa_thread_t *thread, uint8_t priority)
{
    (void)priority;
    return thread != NULL && thread->handle != NULL ? LISA_OK : LISA_FAIL;
}

typedef enum {
    FAKE_THREAD_WAIT_ERROR = -1,
    FAKE_THREAD_WAIT_TIMEOUT = 0,
    FAKE_THREAD_WAIT_FINISHED = 1,
} fake_thread_wait_result_t;

static fake_thread_wait_result_t wait_for_thread(fake_thread_backend_t *backend,
                                                 uint32_t timeout_ms)
{
    struct timespec deadline;
    int ret = 0;

    if (!make_deadline(backend->clock_id, &deadline, timeout_ms) ||
        pthread_mutex_lock(&backend->state_mutex) != 0) {
        return FAKE_THREAD_WAIT_ERROR;
    }
    while (!backend->finished && ret == 0) {
        ret = pthread_cond_timedwait(&backend->finished_cond,
                                     &backend->state_mutex, &deadline);
    }
    bool finished = backend->finished;
    pthread_mutex_unlock(&backend->state_mutex);
    if (finished) {
        return FAKE_THREAD_WAIT_FINISHED;
    }
    return ret == ETIMEDOUT ? FAKE_THREAD_WAIT_TIMEOUT :
                             FAKE_THREAD_WAIT_ERROR;
}

lisa_err_t lisa_thread_delete(lisa_thread_t *thread)
{
    fake_thread_backend_t *backend;
    fake_thread_wait_result_t wait_result;

    if (thread == NULL) {
        pthread_exit(NULL);
    }
    if (thread->handle == NULL) {
        return LISA_FAIL;
    }
    backend = thread->handle;
    if (pthread_equal(pthread_self(), backend->thread)) {
        return LISA_FAIL;
    }

    wait_result = wait_for_thread(backend, FAKE_WAIT_FOREVER_WATCHDOG_MS);
    if (wait_result == FAKE_THREAD_WAIT_ERROR) {
        return LISA_FAIL;
    }
    if (wait_result == FAKE_THREAD_WAIT_TIMEOUT) {
        if (pthread_cancel(backend->thread) != 0) {
            return LISA_FAIL;
        }
        wait_result = wait_for_thread(backend, FAKE_THREAD_CANCEL_WATCHDOG_MS);
        if (wait_result != FAKE_THREAD_WAIT_FINISHED) {
            return LISA_FAIL;
        }
    }
    if (pthread_join(backend->thread, NULL) != 0) {
        return LISA_FAIL;
    }

    if (pthread_cond_destroy(&backend->finished_cond) != 0 ||
        pthread_mutex_destroy(&backend->state_mutex) != 0) {
        abort();
    }
    fake_runtime_resource_release(FAKE_RESOURCE_THREAD);
    lisa_mem_free(backend);
    lisa_mem_free(thread);
    return LISA_OK;
}

lisa_err_t lisa_thread_delay(uint32_t ticks)
{
    if (ticks > UINT32_MAX / 1000U) {
        return LISA_FAIL;
    }
    return lisa_thread_mdelay(ticks * 1000U);
}

lisa_err_t lisa_thread_mdelay(uint32_t ms)
{
    struct timespec delay = {
        .tv_sec = (time_t)(ms / 1000U),
        .tv_nsec = (long)(ms % 1000U) * 1000000L,
    };

    while (nanosleep(&delay, &delay) != 0) {
        if (errno != EINTR) {
            return LISA_FAIL;
        }
    }
    return LISA_OK;
}

lisa_err_t lisa_thread_yield(void)
{
    return sched_yield() == 0 ? LISA_OK : LISA_FAIL;
}

char *lisa_thread_cur_thread_name(void)
{
    return s_current_thread_name;
}
