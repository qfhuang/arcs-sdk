#include "fake_freertos.h"

#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "FreeRTOS.h"
#include "fake_runtime.h"
#include "semphr.h"
#include "stream_buffer.h"
#include "task.h"

#if defined(__APPLE__)
extern int pthread_cond_timedwait_relative_np(
    pthread_cond_t *cond, pthread_mutex_t *mutex,
    const struct timespec *relative_timeout);
#endif

#define FAKE_FREERTOS_WATCHDOG_MS 1000U
#define FAKE_FREERTOS_REGISTRY_MAX 64U
#define FAKE_FREERTOS_CANCEL_POLL_NS 10000000L

typedef enum {
    FAKE_SEMAPHORE_BINARY,
    FAKE_SEMAPHORE_COUNTING,
    FAKE_SEMAPHORE_MUTEX,
} fake_semaphore_kind_t;

struct FakeSemaphore {
    pthread_mutex_t lock;
    pthread_cond_t changed;
    clockid_t clock_id;
    UBaseType_t count;
    UBaseType_t max_count;
    size_t waiters;
    fake_semaphore_kind_t kind;
    pthread_t owner;
    bool has_owner;
    bool deleting;
};

struct FakeTask {
    pthread_t thread;
    pthread_mutex_t lock;
    pthread_cond_t finished_cond;
    clockid_t clock_id;
    TaskFunction_t entry;
    void *arg;
    bool finished;
    bool active_counted;
    bool delete_requested;
    /* Protected by s_registry_lock; true grants sole join/free ownership. */
    bool reaping;
};

static pthread_mutex_t s_tick_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_tick_changed = PTHREAD_COND_INITIALIZER;
static TickType_t s_tick_count;

static pthread_mutex_t s_registry_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_once_t s_registry_once = PTHREAD_ONCE_INIT;
static pthread_cond_t s_registry_changed;
static clockid_t s_registry_clock;
static void *s_tasks[FAKE_FREERTOS_REGISTRY_MAX];
static void *s_semaphores[FAKE_FREERTOS_REGISTRY_MAX];
static void *s_streams[FAKE_FREERTOS_REGISTRY_MAX];
static _Atomic size_t s_active_tasks;
static _Atomic size_t s_task_handles;
static _Atomic size_t s_fallback_issues;
static _Thread_local TaskHandle_t s_current_task;
static pthread_mutex_t s_failure_lock = PTHREAD_MUTEX_INITIALIZER;
static size_t s_fail_create[FAKE_FREERTOS_CREATE_COUNT];
static size_t s_create_attempts[FAKE_FREERTOS_CREATE_COUNT];

static bool fail_create(fake_freertos_create_type_t type)
{
    bool fail = false;

    pthread_mutex_lock(&s_failure_lock);
    if (type < FAKE_FREERTOS_CREATE_COUNT) {
        s_create_attempts[type]++;
        fail = s_fail_create[type] != 0U &&
               s_create_attempts[type] == s_fail_create[type];
    }
    pthread_mutex_unlock(&s_failure_lock);
    return fail;
}

static int init_condition(pthread_cond_t *condition, clockid_t *clock_id)
{
    pthread_condattr_t attributes;
    int result = pthread_condattr_init(&attributes);

    if (result != 0) {
        return result;
    }
    *clock_id = CLOCK_MONOTONIC;
#if !defined(__APPLE__)
    result = pthread_condattr_setclock(&attributes, CLOCK_MONOTONIC);
    if (result != 0) {
        pthread_condattr_destroy(&attributes);
        return result;
    }
#endif
    result = pthread_cond_init(condition, &attributes);
    pthread_condattr_destroy(&attributes);
    return result;
}

static bool make_deadline(clockid_t clock_id, struct timespec *deadline,
                          uint32_t timeout_ms)
{
    time_t seconds = (time_t)(timeout_ms / 1000U);
    time_t sum;

    if (clock_gettime(clock_id, deadline) != 0 ||
        __builtin_add_overflow(deadline->tv_sec, seconds, &sum)) {
        return false;
    }
    deadline->tv_sec = sum;
    deadline->tv_nsec += (long)(timeout_ms % 1000U) * 1000000L;
    if (deadline->tv_nsec >= 1000000000L) {
        if (__builtin_add_overflow(deadline->tv_sec, (time_t)1, &sum)) {
            return false;
        }
        deadline->tv_sec = sum;
        deadline->tv_nsec -= 1000000000L;
    }
    return true;
}

#if defined(__APPLE__)
static bool deadline_remaining(clockid_t clock_id,
                               const struct timespec *deadline,
                               struct timespec *remaining)
{
    struct timespec now;

    if (clock_gettime(clock_id, &now) != 0) {
        return false;
    }
    if (now.tv_sec > deadline->tv_sec ||
        (now.tv_sec == deadline->tv_sec && now.tv_nsec >= deadline->tv_nsec)) {
        remaining->tv_sec = 0;
        remaining->tv_nsec = 0;
        return true;
    }
    remaining->tv_sec = deadline->tv_sec - now.tv_sec;
    remaining->tv_nsec = deadline->tv_nsec - now.tv_nsec;
    if (remaining->tv_nsec < 0) {
        remaining->tv_sec--;
        remaining->tv_nsec += 1000000000L;
    }
    return true;
}
#endif

static int condition_wait_until(pthread_cond_t *condition,
                                pthread_mutex_t *mutex, clockid_t clock_id,
                                const struct timespec *deadline)
{
#if defined(__APPLE__)
    struct timespec remaining;
    int result;

    if (!deadline_remaining(clock_id, deadline, &remaining)) {
        return EINVAL;
    }
    if (remaining.tv_sec == 0 && remaining.tv_nsec == 0) {
        return ETIMEDOUT;
    }
    if (remaining.tv_sec > 0 ||
        remaining.tv_nsec > FAKE_FREERTOS_CANCEL_POLL_NS) {
        remaining.tv_sec = 0;
        remaining.tv_nsec = FAKE_FREERTOS_CANCEL_POLL_NS;
    }
    pthread_testcancel();
    result = pthread_cond_timedwait_relative_np(condition, mutex, &remaining);
    if (result == ETIMEDOUT) {
        if (!deadline_remaining(clock_id, deadline, &remaining)) {
            return EINVAL;
        }
        if (remaining.tv_sec != 0 || remaining.tv_nsec != 0) {
            pthread_testcancel();
            return 0;
        }
    }
    return result;
#else
    (void)clock_id;
    return pthread_cond_timedwait(condition, mutex, deadline);
#endif
}

static void unlock_mutex_cleanup(void *arg)
{
    pthread_mutex_t *mutex = arg;

    (void)pthread_mutex_unlock(mutex);
}

static void init_registry_condition(void)
{
    if (init_condition(&s_registry_changed, &s_registry_clock) != 0) {
        abort();
    }
}

static void registry_lock(void)
{
    if (pthread_once(&s_registry_once, init_registry_condition) != 0 ||
        pthread_mutex_lock(&s_registry_lock) != 0) {
        abort();
    }
}

static void registry_unlock(void)
{
    if (pthread_mutex_unlock(&s_registry_lock) != 0) {
        abort();
    }
}

static uint32_t wait_milliseconds(TickType_t ticks)
{
    if (ticks == portMAX_DELAY || ticks > FAKE_FREERTOS_WATCHDOG_MS) {
        return FAKE_FREERTOS_WATCHDOG_MS;
    }
    return (uint32_t)ticks * (uint32_t)portTICK_PERIOD_MS;
}

static bool registry_add(void **registry, void *value)
{
    bool added = false;

    registry_lock();
    for (size_t i = 0; i < FAKE_FREERTOS_REGISTRY_MAX; ++i) {
        if (registry[i] == NULL) {
            registry[i] = value;
            added = true;
            pthread_cond_broadcast(&s_registry_changed);
            break;
        }
    }
    registry_unlock();
    return added;
}

static void registry_remove(void **registry, const void *value)
{
    registry_lock();
    for (size_t i = 0; i < FAKE_FREERTOS_REGISTRY_MAX; ++i) {
        if (registry[i] == value) {
            registry[i] = NULL;
            pthread_cond_broadcast(&s_registry_changed);
            break;
        }
    }
    registry_unlock();
}

static bool registry_contains(void **registry, const void *value)
{
    bool found = false;

    registry_lock();
    for (size_t i = 0; i < FAKE_FREERTOS_REGISTRY_MAX; ++i) {
        if (registry[i] == value) {
            found = true;
            break;
        }
    }
    registry_unlock();
    return found;
}

static void task_finished_cleanup(void *arg)
{
    TaskHandle_t task = arg;
    bool release_active = false;

    pthread_mutex_lock(&task->lock);
    task->finished = true;
    if (task->active_counted) {
        task->active_counted = false;
        release_active = true;
    }
    pthread_cond_broadcast(&task->finished_cond);
    pthread_mutex_unlock(&task->lock);

    if (release_active) {
        atomic_fetch_sub_explicit(&s_active_tasks, 1U, memory_order_release);
    }
    s_current_task = NULL;
}

static void *task_entry(void *arg)
{
    TaskHandle_t task = arg;

    pthread_setcancelstate(PTHREAD_CANCEL_ENABLE, NULL);
    pthread_setcanceltype(PTHREAD_CANCEL_DEFERRED, NULL);
    s_current_task = task;
    pthread_cleanup_push(task_finished_cleanup, task);
    task->entry(task->arg);
    pthread_cleanup_pop(1);
    return NULL;
}

BaseType_t xTaskCreate(TaskFunction_t entry, const char *name,
                       uint32_t stack_depth, void *arg,
                       UBaseType_t priority, TaskHandle_t *created_task)
{
    TaskHandle_t task;

    (void)name;
    (void)priority;
    if (entry == NULL || stack_depth == 0U || created_task == NULL ||
        fail_create(FAKE_FREERTOS_CREATE_TASK)) {
        return pdFAIL;
    }
    *created_task = NULL;
    task = calloc(1, sizeof(*task));
    if (task == NULL || pthread_mutex_init(&task->lock, NULL) != 0) {
        free(task);
        return pdFAIL;
    }
    if (init_condition(&task->finished_cond, &task->clock_id) != 0) {
        pthread_mutex_destroy(&task->lock);
        free(task);
        return pdFAIL;
    }
    task->entry = entry;
    task->arg = arg;
    task->active_counted = true;
    atomic_fetch_add_explicit(&s_active_tasks, 1U, memory_order_release);
    atomic_fetch_add_explicit(&s_task_handles, 1U, memory_order_release);
    fake_runtime_resource_acquire(FAKE_RESOURCE_THREAD);
    if (pthread_create(&task->thread, NULL, task_entry, task) != 0) {
        fake_runtime_resource_release(FAKE_RESOURCE_THREAD);
        atomic_fetch_sub_explicit(&s_task_handles, 1U, memory_order_release);
        atomic_fetch_sub_explicit(&s_active_tasks, 1U, memory_order_release);
        pthread_cond_destroy(&task->finished_cond);
        pthread_mutex_destroy(&task->lock);
        free(task);
        return pdFAIL;
    }
    if (!registry_add(s_tasks, task)) {
        (void)pthread_cancel(task->thread);
        (void)pthread_join(task->thread, NULL);
        fake_runtime_resource_release(FAKE_RESOURCE_THREAD);
        atomic_fetch_sub_explicit(&s_task_handles, 1U, memory_order_release);
        pthread_cond_destroy(&task->finished_cond);
        pthread_mutex_destroy(&task->lock);
        free(task);
        return pdFAIL;
    }
    *created_task = task;
    return pdPASS;
}

static size_t task_registry_index_locked(const void *handle)
{
    /* Registry users acquire s_registry_lock before task->lock. */
    for (size_t i = 0; i < FAKE_FREERTOS_REGISTRY_MAX; ++i) {
        if (s_tasks[i] == handle) {
            return i;
        }
    }
    return FAKE_FREERTOS_REGISTRY_MAX;
}

static TaskHandle_t claim_task(TaskHandle_t handle)
{
    struct timespec deadline;
    TaskHandle_t claimed = NULL;
    int wait_result = 0;

    registry_lock();
    if (!make_deadline(s_registry_clock, &deadline,
                       FAKE_FREERTOS_WATCHDOG_MS)) {
        registry_unlock();
        abort();
    }
    pthread_cleanup_push(unlock_mutex_cleanup, &s_registry_lock);
    while (wait_result == 0) {
        size_t index = task_registry_index_locked(handle);

        if (index == FAKE_FREERTOS_REGISTRY_MAX) {
            break;
        }
        claimed = s_tasks[index];
        if (!claimed->reaping) {
            claimed->reaping = true;
            break;
        }
        claimed = NULL;
        wait_result = condition_wait_until(&s_registry_changed,
                                           &s_registry_lock,
                                           s_registry_clock, &deadline);
    }
    pthread_cleanup_pop(0);
    registry_unlock();
    if (wait_result != 0) {
        abort();
    }
    return claimed;
}

static TaskHandle_t claim_finished_task(void)
{
    TaskHandle_t claimed = NULL;

    registry_lock();
    for (size_t i = 0; i < FAKE_FREERTOS_REGISTRY_MAX; ++i) {
        TaskHandle_t task = s_tasks[i];
        bool finished;

        if (task == NULL || task->reaping) {
            continue;
        }
        pthread_mutex_lock(&task->lock);
        finished = task->finished;
        pthread_mutex_unlock(&task->lock);
        if (finished) {
            task->reaping = true;
            claimed = task;
            break;
        }
    }
    registry_unlock();
    return claimed;
}

static TaskHandle_t claim_any_task(void)
{
    struct timespec deadline;
    TaskHandle_t claimed = NULL;
    int wait_result = 0;
    bool registry_empty = false;

    registry_lock();
    if (!make_deadline(s_registry_clock, &deadline,
                       FAKE_FREERTOS_WATCHDOG_MS)) {
        registry_unlock();
        abort();
    }
    pthread_cleanup_push(unlock_mutex_cleanup, &s_registry_lock);
    while (wait_result == 0) {
        registry_empty = true;
        for (size_t i = 0; i < FAKE_FREERTOS_REGISTRY_MAX; ++i) {
            TaskHandle_t task = s_tasks[i];

            if (task == NULL) {
                continue;
            }
            registry_empty = false;
            if (!task->reaping) {
                task->reaping = true;
                claimed = task;
                break;
            }
        }
        if (claimed != NULL || registry_empty) {
            break;
        }
        wait_result = condition_wait_until(&s_registry_changed,
                                           &s_registry_lock,
                                           s_registry_clock, &deadline);
    }
    pthread_cleanup_pop(0);
    registry_unlock();
    if (wait_result != 0) {
        abort();
    }
    return claimed;
}

static void release_task_claim(TaskHandle_t task)
{
    registry_lock();
    size_t index = task_registry_index_locked(task);
    TaskHandle_t registered = index == FAKE_FREERTOS_REGISTRY_MAX ? NULL :
                                                                    s_tasks[index];
    if (registered != NULL && registered->reaping) {
        registered->reaping = false;
        pthread_cond_broadcast(&s_registry_changed);
    }
    registry_unlock();
}

static void release_task_claim_cleanup(void *arg)
{
    release_task_claim(arg);
}

static void destroy_claimed_task(TaskHandle_t task)
{
    registry_lock();
    size_t index = task_registry_index_locked(task);
    TaskHandle_t registered = index == FAKE_FREERTOS_REGISTRY_MAX ? NULL :
                                                                    s_tasks[index];
    if (registered == NULL || !registered->reaping) {
        registry_unlock();
        abort();
    }
    s_tasks[index] = NULL;
    pthread_cond_broadcast(&s_registry_changed);
    registry_unlock();

    if (pthread_cond_destroy(&task->finished_cond) != 0 ||
        pthread_mutex_destroy(&task->lock) != 0) {
        abort();
    }
    fake_runtime_resource_release(FAKE_RESOURCE_THREAD);
    atomic_fetch_sub_explicit(&s_task_handles, 1U, memory_order_release);
    free(task);
}

static bool delete_claimed_task(TaskHandle_t task)
{
    struct timespec deadline;
    int wait_result = 0;
    bool finished = false;
    bool joined = false;

    pthread_cleanup_push(release_task_claim_cleanup, task);
    if (make_deadline(task->clock_id, &deadline,
                      FAKE_FREERTOS_WATCHDOG_MS)) {
        pthread_mutex_lock(&task->lock);
        task->delete_requested = true;
        pthread_cleanup_push(unlock_mutex_cleanup, &task->lock);
        if (!task->finished) {
            if (pthread_cancel(task->thread) != 0) {
                wait_result = EINVAL;
            }
            while (!task->finished && wait_result == 0) {
                wait_result = condition_wait_until(&task->finished_cond,
                                                   &task->lock,
                                                   task->clock_id, &deadline);
            }
        }
        finished = task->finished;
        pthread_cleanup_pop(0);
        pthread_mutex_unlock(&task->lock);
        if (finished && pthread_join(task->thread, NULL) == 0) {
            joined = true;
        }
    }
    pthread_cleanup_pop(0);

    if (!joined) {
        release_task_claim(task);
        return false;
    }
    destroy_claimed_task(task);
    return true;
}

void vTaskDelete(TaskHandle_t task)
{
    if (task == NULL || task == s_current_task) {
        pthread_exit(NULL);
    }
    task = claim_task(task);
    if (task != NULL && !delete_claimed_task(task)) {
        abort();
    }
}

void vTaskDelay(TickType_t ticks)
{
    pthread_mutex_lock(&s_tick_lock);
    s_tick_count += ticks;
    pthread_cond_broadcast(&s_tick_changed);
    pthread_mutex_unlock(&s_tick_lock);
    pthread_testcancel();
    sched_yield();
}

TickType_t xTaskGetTickCount(void)
{
    TickType_t ticks;

    pthread_mutex_lock(&s_tick_lock);
    ticks = s_tick_count;
    pthread_mutex_unlock(&s_tick_lock);
    return ticks;
}

void fake_task_yield(void)
{
    pthread_testcancel();
    sched_yield();
}

static SemaphoreHandle_t create_semaphore(fake_semaphore_kind_t kind,
                                          UBaseType_t max_count,
                                          UBaseType_t initial_count)
{
    SemaphoreHandle_t semaphore;

    fake_freertos_create_type_t create_type =
        kind == FAKE_SEMAPHORE_MUTEX ? FAKE_FREERTOS_CREATE_MUTEX :
        kind == FAKE_SEMAPHORE_BINARY ? FAKE_FREERTOS_CREATE_BINARY_SEMAPHORE :
                                        FAKE_FREERTOS_CREATE_COUNTING_SEMAPHORE;

    if (max_count == 0U || initial_count > max_count || fail_create(create_type)) {
        return NULL;
    }
    semaphore = calloc(1, sizeof(*semaphore));
    if (semaphore == NULL || pthread_mutex_init(&semaphore->lock, NULL) != 0) {
        free(semaphore);
        return NULL;
    }
    if (init_condition(&semaphore->changed, &semaphore->clock_id) != 0) {
        pthread_mutex_destroy(&semaphore->lock);
        free(semaphore);
        return NULL;
    }
    semaphore->kind = kind;
    semaphore->max_count = max_count;
    semaphore->count = initial_count;
    if (!registry_add(s_semaphores, semaphore)) {
        pthread_cond_destroy(&semaphore->changed);
        pthread_mutex_destroy(&semaphore->lock);
        free(semaphore);
        return NULL;
    }
    fake_runtime_resource_acquire(kind == FAKE_SEMAPHORE_MUTEX ?
                                  FAKE_RESOURCE_MUTEX :
                                  FAKE_RESOURCE_SEMAPHORE);
    return semaphore;
}

SemaphoreHandle_t xSemaphoreCreateBinary(void)
{
    return create_semaphore(FAKE_SEMAPHORE_BINARY, 1U, 0U);
}

SemaphoreHandle_t xSemaphoreCreateCounting(UBaseType_t max_count,
                                           UBaseType_t initial_count)
{
    return create_semaphore(FAKE_SEMAPHORE_COUNTING, max_count, initial_count);
}

SemaphoreHandle_t xSemaphoreCreateMutex(void)
{
    return create_semaphore(FAKE_SEMAPHORE_MUTEX, 1U, 1U);
}

static void semaphore_wait_cleanup(void *arg)
{
    SemaphoreHandle_t semaphore = arg;

    if (semaphore->waiters > 0U) {
        semaphore->waiters--;
    }
    pthread_cond_broadcast(&semaphore->changed);
    pthread_mutex_unlock(&semaphore->lock);
}

BaseType_t xSemaphoreTake(SemaphoreHandle_t semaphore, TickType_t ticks_to_wait)
{
    struct timespec deadline;
    BaseType_t result = pdFALSE;
    int wait_result = 0;

    if (semaphore == NULL ||
        !make_deadline(semaphore->clock_id, &deadline,
                       wait_milliseconds(ticks_to_wait)) ||
        pthread_mutex_lock(&semaphore->lock) != 0) {
        return pdFALSE;
    }
    semaphore->waiters++;
    pthread_cleanup_push(semaphore_wait_cleanup, semaphore);
    while (semaphore->count == 0U && !semaphore->deleting && wait_result == 0) {
        if (ticks_to_wait == 0U) {
            wait_result = ETIMEDOUT;
            break;
        }
        wait_result = condition_wait_until(&semaphore->changed,
                                           &semaphore->lock,
                                           semaphore->clock_id, &deadline);
    }
    if (!semaphore->deleting && semaphore->count > 0U) {
        semaphore->count--;
        if (semaphore->kind == FAKE_SEMAPHORE_MUTEX) {
            semaphore->owner = pthread_self();
            semaphore->has_owner = true;
        }
        result = pdTRUE;
    }
    pthread_cleanup_pop(1);
    return result;
}

BaseType_t xSemaphoreGive(SemaphoreHandle_t semaphore)
{
    BaseType_t result = pdFALSE;

    if (semaphore == NULL || pthread_mutex_lock(&semaphore->lock) != 0) {
        return pdFALSE;
    }
    if (!semaphore->deleting && semaphore->count < semaphore->max_count &&
        (semaphore->kind != FAKE_SEMAPHORE_MUTEX ||
         (semaphore->has_owner &&
          pthread_equal(semaphore->owner, pthread_self())))) {
        semaphore->count++;
        semaphore->has_owner = false;
        pthread_cond_signal(&semaphore->changed);
        result = pdTRUE;
    }
    pthread_mutex_unlock(&semaphore->lock);
    return result;
}

static bool destroy_semaphore(SemaphoreHandle_t semaphore, bool force)
{
    struct timespec deadline;
    int wait_result = 0;
    bool can_destroy;

    if (semaphore == NULL) {
        return true;
    }
    if (!make_deadline(semaphore->clock_id, &deadline,
                       FAKE_FREERTOS_WATCHDOG_MS) ||
        pthread_mutex_lock(&semaphore->lock) != 0) {
        return false;
    }
    semaphore->deleting = true;
    pthread_cond_broadcast(&semaphore->changed);
    pthread_cleanup_push(unlock_mutex_cleanup, &semaphore->lock);
    while (semaphore->waiters > 0U && wait_result == 0) {
        wait_result = condition_wait_until(&semaphore->changed,
                                           &semaphore->lock,
                                           semaphore->clock_id, &deadline);
    }
    if (force && semaphore->kind == FAKE_SEMAPHORE_MUTEX &&
        semaphore->has_owner) {
        semaphore->has_owner = false;
        semaphore->count = semaphore->max_count;
        atomic_fetch_add_explicit(&s_fallback_issues, 1U,
                                  memory_order_release);
    }
    can_destroy = semaphore->waiters == 0U &&
                  (semaphore->kind != FAKE_SEMAPHORE_MUTEX ||
                   !semaphore->has_owner);
    pthread_cleanup_pop(0);
    pthread_mutex_unlock(&semaphore->lock);
    if (!can_destroy) {
        return false;
    }
    registry_remove(s_semaphores, semaphore);
    if (pthread_cond_destroy(&semaphore->changed) != 0 ||
        pthread_mutex_destroy(&semaphore->lock) != 0) {
        abort();
    }
    fake_runtime_resource_release(semaphore->kind == FAKE_SEMAPHORE_MUTEX ?
                                  FAKE_RESOURCE_MUTEX :
                                  FAKE_RESOURCE_SEMAPHORE);
    free(semaphore);
    return true;
}

void vSemaphoreDelete(SemaphoreHandle_t semaphore)
{
    if (!destroy_semaphore(semaphore, false)) {
        abort();
    }
}

static void stream_wait_cleanup(void *arg)
{
    StreamBufferHandle_t stream = arg;

    if (stream->waiters > 0U) {
        stream->waiters--;
    }
    pthread_cond_broadcast(&stream->can_read);
    pthread_cond_broadcast(&stream->can_write);
    pthread_mutex_unlock(&stream->lock);
}

StreamBufferHandle_t xStreamBufferCreateStatic(
    size_t buffer_size_bytes, size_t trigger_level_bytes,
    uint8_t *storage_area, StaticStreamBuffer_t *stream)
{
    clockid_t write_clock;

    if (buffer_size_bytes == 0U || storage_area == NULL || stream == NULL ||
        fail_create(FAKE_FREERTOS_CREATE_STATIC_STREAM) ||
        trigger_level_bytes > buffer_size_bytes) {
        return NULL;
    }
    if (registry_contains(s_streams, stream)) {
        if (pthread_mutex_lock(&stream->lock) != 0) {
            return NULL;
        }
        if (stream->waiters != 0U || stream->deleting) {
            pthread_mutex_unlock(&stream->lock);
            return NULL;
        }
        stream->storage = storage_area;
        stream->capacity = buffer_size_bytes;
        stream->trigger_level = trigger_level_bytes == 0U ? 1U : trigger_level_bytes;
        stream->head = 0U;
        stream->tail = 0U;
        stream->used = 0U;
        pthread_mutex_unlock(&stream->lock);
        return stream;
    }

    memset(stream, 0, sizeof(*stream));
    if (pthread_mutex_init(&stream->lock, NULL) != 0) {
        return NULL;
    }
    if (init_condition(&stream->can_read, &stream->clock_id) != 0) {
        pthread_mutex_destroy(&stream->lock);
        return NULL;
    }
    if (init_condition(&stream->can_write, &write_clock) != 0 ||
        write_clock != stream->clock_id) {
        pthread_cond_destroy(&stream->can_read);
        pthread_mutex_destroy(&stream->lock);
        return NULL;
    }
    stream->storage = storage_area;
    stream->capacity = buffer_size_bytes;
    stream->trigger_level = trigger_level_bytes == 0U ? 1U : trigger_level_bytes;
    stream->initialized = true;
    if (!registry_add(s_streams, stream)) {
        pthread_cond_destroy(&stream->can_write);
        pthread_cond_destroy(&stream->can_read);
        pthread_mutex_destroy(&stream->lock);
        memset(stream, 0, sizeof(*stream));
        return NULL;
    }
    fake_runtime_resource_acquire(FAKE_RESOURCE_STREAM_BUFFER);
    return stream;
}

static void stream_copy_in(StreamBufferHandle_t stream, const uint8_t *data,
                           size_t length)
{
    size_t first = length;

    if (first > stream->capacity - stream->tail) {
        first = stream->capacity - stream->tail;
    }
    memcpy(&stream->storage[stream->tail], data, first);
    memcpy(stream->storage, &data[first], length - first);
    stream->tail = (stream->tail + length) % stream->capacity;
    stream->used += length;
}

static void stream_copy_out(StreamBufferHandle_t stream, uint8_t *data,
                            size_t length)
{
    size_t first = length;

    if (first > stream->capacity - stream->head) {
        first = stream->capacity - stream->head;
    }
    memcpy(data, &stream->storage[stream->head], first);
    memcpy(&data[first], stream->storage, length - first);
    stream->head = (stream->head + length) % stream->capacity;
    stream->used -= length;
}

size_t xStreamBufferSend(StreamBufferHandle_t stream, const void *data,
                         size_t data_length, TickType_t ticks_to_wait)
{
    struct timespec deadline;
    size_t sent = 0U;
    int wait_result = 0;

    if (stream == NULL || !stream->initialized || data == NULL ||
        data_length == 0U ||
        !make_deadline(stream->clock_id, &deadline,
                       wait_milliseconds(ticks_to_wait)) ||
        pthread_mutex_lock(&stream->lock) != 0) {
        return 0U;
    }
    stream->waiters++;
    pthread_cleanup_push(stream_wait_cleanup, stream);
    while (stream->used == stream->capacity && !stream->deleting &&
           wait_result == 0) {
        if (ticks_to_wait == 0U) {
            wait_result = ETIMEDOUT;
            break;
        }
        wait_result = condition_wait_until(&stream->can_write, &stream->lock,
                                           stream->clock_id, &deadline);
    }
    if (!stream->deleting && stream->used < stream->capacity) {
        sent = stream->capacity - stream->used;
        if (sent > data_length) {
            sent = data_length;
        }
        stream_copy_in(stream, data, sent);
        pthread_cond_broadcast(&stream->can_read);
    }
    pthread_cleanup_pop(1);
    return sent;
}

size_t xStreamBufferReceive(StreamBufferHandle_t stream, void *data,
                            size_t buffer_length, TickType_t ticks_to_wait)
{
    struct timespec deadline;
    size_t received = 0U;
    int wait_result = 0;

    if (stream == NULL || !stream->initialized || data == NULL ||
        buffer_length == 0U ||
        !make_deadline(stream->clock_id, &deadline,
                       wait_milliseconds(ticks_to_wait)) ||
        pthread_mutex_lock(&stream->lock) != 0) {
        return 0U;
    }
    stream->waiters++;
    pthread_cleanup_push(stream_wait_cleanup, stream);
    while (stream->used < stream->trigger_level && !stream->deleting &&
           wait_result == 0) {
        if (ticks_to_wait == 0U) {
            wait_result = ETIMEDOUT;
            break;
        }
        wait_result = condition_wait_until(&stream->can_read, &stream->lock,
                                           stream->clock_id, &deadline);
    }
    if (!stream->deleting && stream->used > 0U) {
        received = stream->used;
        if (received > buffer_length) {
            received = buffer_length;
        }
        stream_copy_out(stream, data, received);
        pthread_cond_broadcast(&stream->can_write);
    }
    pthread_cleanup_pop(1);
    return received;
}

BaseType_t xStreamBufferReset(StreamBufferHandle_t stream)
{
    BaseType_t result = pdFAIL;

    if (stream == NULL || !stream->initialized ||
        pthread_mutex_lock(&stream->lock) != 0) {
        return pdFAIL;
    }
    if (!stream->deleting && stream->waiters == 0U) {
        stream->head = 0U;
        stream->tail = 0U;
        stream->used = 0U;
        result = pdPASS;
    }
    pthread_mutex_unlock(&stream->lock);
    return result;
}

size_t xStreamBufferBytesAvailable(StreamBufferHandle_t stream)
{
    size_t available = 0U;

    if (stream == NULL || !stream->initialized ||
        pthread_mutex_lock(&stream->lock) != 0) {
        return 0U;
    }
    if (!stream->deleting) {
        available = stream->used;
    }
    pthread_mutex_unlock(&stream->lock);
    return available;
}

void vStreamBufferDelete(StreamBufferHandle_t stream)
{
    struct timespec deadline;
    int wait_result = 0;
    bool can_destroy;

    if (stream == NULL || !stream->initialized) {
        return;
    }
    if (!make_deadline(stream->clock_id, &deadline,
                       FAKE_FREERTOS_WATCHDOG_MS) ||
        pthread_mutex_lock(&stream->lock) != 0) {
        abort();
    }
    stream->deleting = true;
    pthread_cond_broadcast(&stream->can_read);
    pthread_cond_broadcast(&stream->can_write);
    pthread_cleanup_push(unlock_mutex_cleanup, &stream->lock);
    while (stream->waiters > 0U && wait_result == 0) {
        wait_result = condition_wait_until(&stream->can_read, &stream->lock,
                                           stream->clock_id, &deadline);
    }
    can_destroy = stream->waiters == 0U;
    pthread_cleanup_pop(0);
    pthread_mutex_unlock(&stream->lock);
    if (!can_destroy) {
        abort();
    }
    registry_remove(s_streams, stream);
    if (pthread_cond_destroy(&stream->can_write) != 0 ||
        pthread_cond_destroy(&stream->can_read) != 0 ||
        pthread_mutex_destroy(&stream->lock) != 0) {
        abort();
    }
    memset(stream, 0, sizeof(*stream));
    fake_runtime_resource_release(FAKE_RESOURCE_STREAM_BUFFER);
}

void fake_freertos_reset(void)
{
    pthread_mutex_lock(&s_tick_lock);
    s_tick_count = 0U;
    pthread_cond_broadcast(&s_tick_changed);
    pthread_mutex_unlock(&s_tick_lock);
    atomic_store_explicit(&s_fallback_issues, 0U, memory_order_release);
    pthread_mutex_lock(&s_failure_lock);
    memset(s_fail_create, 0, sizeof(s_fail_create));
    memset(s_create_attempts, 0, sizeof(s_create_attempts));
    pthread_mutex_unlock(&s_failure_lock);
}

void fake_freertos_fail_create(fake_freertos_create_type_t type,
                                size_t nth_attempt)
{
    if (type >= FAKE_FREERTOS_CREATE_COUNT) {
        return;
    }
    pthread_mutex_lock(&s_failure_lock);
    s_fail_create[type] = nth_attempt;
    s_create_attempts[type] = 0U;
    pthread_mutex_unlock(&s_failure_lock);
}

size_t fake_freertos_create_attempts(fake_freertos_create_type_t type)
{
    size_t attempts = 0U;

    pthread_mutex_lock(&s_failure_lock);
    if (type < FAKE_FREERTOS_CREATE_COUNT) {
        attempts = s_create_attempts[type];
    }
    pthread_mutex_unlock(&s_failure_lock);
    return attempts;
}

static void *registry_first(void **registry)
{
    void *value = NULL;

    registry_lock();
    for (size_t i = 0; i < FAKE_FREERTOS_REGISTRY_MAX; ++i) {
        if (registry[i] != NULL) {
            value = registry[i];
            break;
        }
    }
    registry_unlock();
    return value;
}

size_t fake_freertos_reap_finished_tasks(void)
{
    size_t reaped = 0U;
    TaskHandle_t task;

    while ((task = claim_finished_task()) != NULL) {
        if (!delete_claimed_task(task)) {
            break;
        }
        reaped++;
    }
    return reaped;
}

void fake_freertos_force_cleanup(void)
{
    TaskHandle_t task;
    SemaphoreHandle_t semaphore;
    StreamBufferHandle_t stream;

    while ((task = claim_any_task()) != NULL) {
        if (!delete_claimed_task(task)) {
            abort();
        }
    }
    while ((semaphore = registry_first(s_semaphores)) != NULL) {
        if (!destroy_semaphore(semaphore, true)) {
            break;
        }
    }
    while ((stream = registry_first(s_streams)) != NULL) {
        vStreamBufferDelete(stream);
    }
}

size_t fake_freertos_release_abandoned_static_streams(void)
{
    size_t released = 0U;
    StreamBufferHandle_t stream;

    while ((stream = registry_first(s_streams)) != NULL) {
        vStreamBufferDelete(stream);
        released++;
    }
    return released;
}

bool fake_freertos_task_finished(TaskHandle_t task)
{
    bool finished = false;

    if (task == NULL) {
        return false;
    }
    registry_lock();
    for (size_t i = 0; i < FAKE_FREERTOS_REGISTRY_MAX; ++i) {
        if (s_tasks[i] == task) {
            pthread_mutex_lock(&task->lock);
            finished = task->finished;
            pthread_mutex_unlock(&task->lock);
            break;
        }
    }
    registry_unlock();
    return finished;
}

bool fake_freertos_task_is_registered(TaskHandle_t task)
{
    return task != NULL && registry_contains(s_tasks, task);
}

bool fake_freertos_task_delete_requested(TaskHandle_t task)
{
    bool requested = false;

    if (task == NULL) {
        return false;
    }
    registry_lock();
    for (size_t i = 0; i < FAKE_FREERTOS_REGISTRY_MAX; ++i) {
        if (s_tasks[i] == task) {
            pthread_mutex_lock(&task->lock);
            requested = task->delete_requested;
            pthread_mutex_unlock(&task->lock);
            break;
        }
    }
    registry_unlock();
    return requested;
}

bool fake_freertos_no_active_tasks(void *ctx)
{
    (void)ctx;
    return atomic_load_explicit(&s_active_tasks, memory_order_acquire) == 0U;
}

bool fake_freertos_no_live_tasks(void *ctx)
{
    (void)ctx;
    return atomic_load_explicit(&s_task_handles, memory_order_acquire) == 0U;
}

size_t fake_freertos_fallback_issue_count(void)
{
    return atomic_load_explicit(&s_fallback_issues, memory_order_acquire);
}
