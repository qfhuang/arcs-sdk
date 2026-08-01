#include "fake_runtime.h"

#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "unity.h"

#define FAKE_ALLOCATION_TABLE_MAX 4096

fake_runtime_state_t g_fake_runtime = {
    .fail_alloc_index = -1,
};
bool g_fake_inside_interrupt;

static pthread_mutex_t s_runtime_lock = PTHREAD_MUTEX_INITIALIZER;
static void *s_allocations[FAKE_ALLOCATION_TABLE_MAX];
static unsigned char s_reallocation_marker;
static int s_fail_mutex_lock_index = -1;
static int s_mutex_lock_attempts;
static pthread_cond_t s_mutex_delete_cond = PTHREAD_COND_INITIALIZER;
static bool s_block_next_mutex_delete;
static bool s_mutex_delete_blocked;
static bool s_mutex_delete_released;
static const void *s_blocked_mutex;
static unsigned int s_mutex_delete_calls;
static unsigned int s_duplicate_mutex_delete_calls;

static size_t *resource_count(fake_resource_t resource)
{
    switch (resource) {
    case FAKE_RESOURCE_MUTEX:
        return &g_fake_runtime.live_mutexes;
    case FAKE_RESOURCE_SEMAPHORE:
        return &g_fake_runtime.live_semaphores;
    case FAKE_RESOURCE_THREAD:
        return &g_fake_runtime.live_threads;
    case FAKE_RESOURCE_STREAM_BUFFER:
        return &g_fake_runtime.live_stream_buffers;
    case FAKE_RESOURCE_RX_BUFFER:
        return &g_fake_runtime.unreleased_rx_buffers;
    case FAKE_RESOURCE_TX_BUFFER:
        return &g_fake_runtime.unsubmitted_tx_buffers;
    default:
        return NULL;
    }
}

static const char *call_name(fake_call_t call)
{
    static const char *const names[] = {
        "NONE", "CARD_OPEN", "CARD_CLOSE", "CARD_READ", "CARD_WRITE",
        "AUDIO_CONFIG", "AUDIO_START", "AUDIO_STOP", "AUDIO_WRITE",
        "I2S_READ", "I2S_WRITE", "BT_OPEN", "BT_CLOSE", "BT_WRITE",
        "BT_DRAIN", "TUNER_INIT", "TUNER_START", "TUNER_STOP",
        "TUNER_TX_SUBMIT", "TUNER_RX_RELEASE", "TUNER_CLEANUP",
        "TUNER_ENABLE", "TUNER_SET_SAMPLERATE", "TUNER_SET_PARAM",
        "TUNER_SET_LIMITER", "TUNER_SET_VOLUME", "TUNER_ADD_CALLBACK",
        "TUNER_REMOVE_CALLBACK", "TUNER_STREAM_ENABLE",
        "TUNER_STREAM_DISABLE", "TUNER_TX_ALLOC", "TUNER_STREAM_KICK",
        "TUNER_RX_GET",
    };

    if (call < FAKE_CALL_NONE ||
        (size_t)call >= sizeof(names) / sizeof(names[0])) {
        return "UNKNOWN";
    }
    return names[call];
}

void fake_runtime_reset(void)
{
    pthread_mutex_lock(&s_runtime_lock);
    memset(g_fake_runtime.calls, 0, sizeof(g_fake_runtime.calls));
    g_fake_runtime.call_count = 0;
    g_fake_runtime.fail_alloc_index = -1;
    g_fake_runtime.allocation_attempts = 0;
    g_fake_inside_interrupt = false;
    s_fail_mutex_lock_index = -1;
    s_mutex_lock_attempts = 0;
    s_block_next_mutex_delete = false;
    s_mutex_delete_blocked = false;
    s_mutex_delete_released = true;
    s_blocked_mutex = NULL;
    s_mutex_delete_calls = 0;
    s_duplicate_mutex_delete_calls = 0;
    pthread_cond_broadcast(&s_mutex_delete_cond);
    pthread_mutex_unlock(&s_runtime_lock);
}

void fake_runtime_set_inside_interrupt(bool inside_interrupt)
{
    pthread_mutex_lock(&s_runtime_lock);
    g_fake_inside_interrupt = inside_interrupt;
    pthread_mutex_unlock(&s_runtime_lock);
}

void fake_runtime_fail_mutex_lock(int lock_index)
{
    pthread_mutex_lock(&s_runtime_lock);
    s_fail_mutex_lock_index = lock_index > 0 ? lock_index : -1;
    s_mutex_lock_attempts = 0;
    pthread_mutex_unlock(&s_runtime_lock);
}

bool fake_runtime_mutex_lock_should_fail(void)
{
    bool fail;

    pthread_mutex_lock(&s_runtime_lock);
    s_mutex_lock_attempts++;
    fail = s_fail_mutex_lock_index > 0 &&
           s_mutex_lock_attempts == s_fail_mutex_lock_index;
    pthread_mutex_unlock(&s_runtime_lock);
    return fail;
}

void fake_runtime_block_next_mutex_delete(void)
{
    pthread_mutex_lock(&s_runtime_lock);
    s_block_next_mutex_delete = true;
    s_mutex_delete_blocked = false;
    s_mutex_delete_released = false;
    s_blocked_mutex = NULL;
    pthread_mutex_unlock(&s_runtime_lock);
}

bool fake_runtime_wait_mutex_delete_blocked(unsigned int timeout_ms)
{
    struct timespec deadline;
    int result = 0;

    if (clock_gettime(CLOCK_REALTIME, &deadline) != 0) {
        return false;
    }
    deadline.tv_sec += (time_t)(timeout_ms / 1000U);
    deadline.tv_nsec += (long)(timeout_ms % 1000U) * 1000000L;
    if (deadline.tv_nsec >= 1000000000L) {
        deadline.tv_sec++;
        deadline.tv_nsec -= 1000000000L;
    }

    pthread_mutex_lock(&s_runtime_lock);
    while (!s_mutex_delete_blocked && result == 0) {
        result = pthread_cond_timedwait(&s_mutex_delete_cond, &s_runtime_lock,
                                        &deadline);
    }
    bool blocked = s_mutex_delete_blocked;
    pthread_mutex_unlock(&s_runtime_lock);
    return blocked;
}

void fake_runtime_release_mutex_delete(void)
{
    pthread_mutex_lock(&s_runtime_lock);
    s_mutex_delete_released = true;
    pthread_cond_broadcast(&s_mutex_delete_cond);
    pthread_mutex_unlock(&s_runtime_lock);
}

bool fake_runtime_mutex_delete_begin(const void *mutex)
{
    pthread_mutex_lock(&s_runtime_lock);
    s_mutex_delete_calls++;
    if (s_mutex_delete_blocked && s_blocked_mutex == mutex) {
        s_duplicate_mutex_delete_calls++;
        pthread_mutex_unlock(&s_runtime_lock);
        return false;
    }
    if (s_block_next_mutex_delete) {
        s_block_next_mutex_delete = false;
        s_mutex_delete_blocked = true;
        s_blocked_mutex = mutex;
        pthread_cond_broadcast(&s_mutex_delete_cond);
        while (!s_mutex_delete_released) {
            pthread_cond_wait(&s_mutex_delete_cond, &s_runtime_lock);
        }
        s_mutex_delete_blocked = false;
        s_blocked_mutex = NULL;
        pthread_cond_broadcast(&s_mutex_delete_cond);
    }
    pthread_mutex_unlock(&s_runtime_lock);
    return true;
}

unsigned int fake_runtime_mutex_delete_calls(void)
{
    unsigned int calls;

    pthread_mutex_lock(&s_runtime_lock);
    calls = s_mutex_delete_calls;
    pthread_mutex_unlock(&s_runtime_lock);
    return calls;
}

unsigned int fake_runtime_duplicate_mutex_delete_calls(void)
{
    unsigned int calls;

    pthread_mutex_lock(&s_runtime_lock);
    calls = s_duplicate_mutex_delete_calls;
    pthread_mutex_unlock(&s_runtime_lock);
    return calls;
}

void fake_runtime_record(fake_call_t call)
{
    pthread_mutex_lock(&s_runtime_lock);
    if (g_fake_runtime.call_count < FAKE_CALL_HISTORY_MAX) {
        g_fake_runtime.calls[g_fake_runtime.call_count++] = call;
    }
    pthread_mutex_unlock(&s_runtime_lock);
}

void fake_runtime_fail_allocation(int allocation_index)
{
    pthread_mutex_lock(&s_runtime_lock);
    g_fake_runtime.fail_alloc_index = allocation_index > 0 ? allocation_index : -1;
    g_fake_runtime.allocation_attempts = 0;
    pthread_mutex_unlock(&s_runtime_lock);
}

bool fake_runtime_allocation_should_fail(void)
{
    bool fail;

    pthread_mutex_lock(&s_runtime_lock);
    g_fake_runtime.allocation_attempts++;
    fail = g_fake_runtime.fail_alloc_index > 0 &&
           g_fake_runtime.allocation_attempts == g_fake_runtime.fail_alloc_index;
    pthread_mutex_unlock(&s_runtime_lock);
    return fail;
}

bool fake_runtime_track_allocation(void *ptr)
{
    bool tracked = false;
    size_t empty_index = FAKE_ALLOCATION_TABLE_MAX;

    if (ptr == NULL) {
        return false;
    }

    pthread_mutex_lock(&s_runtime_lock);
    for (size_t i = 0; i < FAKE_ALLOCATION_TABLE_MAX; ++i) {
        if (s_allocations[i] == ptr) {
            empty_index = FAKE_ALLOCATION_TABLE_MAX;
            break;
        }
        if (s_allocations[i] == NULL && empty_index == FAKE_ALLOCATION_TABLE_MAX) {
            empty_index = i;
        }
    }
    if (empty_index != FAKE_ALLOCATION_TABLE_MAX) {
        s_allocations[empty_index] = ptr;
        g_fake_runtime.outstanding_allocations++;
        tracked = true;
    }
    pthread_mutex_unlock(&s_runtime_lock);
    return tracked;
}

bool fake_runtime_is_allocation_tracked(const void *ptr)
{
    bool tracked = false;

    if (ptr == NULL) {
        return false;
    }

    pthread_mutex_lock(&s_runtime_lock);
    for (size_t i = 0; i < FAKE_ALLOCATION_TABLE_MAX; ++i) {
        if (s_allocations[i] == ptr) {
            tracked = true;
            break;
        }
    }
    pthread_mutex_unlock(&s_runtime_lock);
    return tracked;
}

bool fake_runtime_replace_allocation(void *old_ptr, void *new_ptr)
{
    size_t old_index = FAKE_ALLOCATION_TABLE_MAX;

    if (old_ptr == NULL || new_ptr == NULL) {
        return false;
    }

    pthread_mutex_lock(&s_runtime_lock);
    for (size_t i = 0; i < FAKE_ALLOCATION_TABLE_MAX; ++i) {
        if (s_allocations[i] == old_ptr) {
            old_index = i;
        }
        if (s_allocations[i] == new_ptr && s_allocations[i] != old_ptr) {
            pthread_mutex_unlock(&s_runtime_lock);
            return false;
        }
    }
    if (old_index != FAKE_ALLOCATION_TABLE_MAX) {
        s_allocations[old_index] = new_ptr;
    }
    pthread_mutex_unlock(&s_runtime_lock);
    return old_index != FAKE_ALLOCATION_TABLE_MAX;
}

bool fake_runtime_reserve_reallocation(void *ptr, size_t *slot)
{
    bool reserved = false;

    if (ptr == NULL || slot == NULL) {
        return false;
    }

    pthread_mutex_lock(&s_runtime_lock);
    for (size_t i = 0; i < FAKE_ALLOCATION_TABLE_MAX; ++i) {
        if (s_allocations[i] == ptr) {
            s_allocations[i] = &s_reallocation_marker;
            *slot = i;
            reserved = true;
            break;
        }
    }
    pthread_mutex_unlock(&s_runtime_lock);
    return reserved;
}

bool fake_runtime_finish_reallocation(size_t slot, void *ptr)
{
    bool finished = false;

    if (slot >= FAKE_ALLOCATION_TABLE_MAX || ptr == NULL) {
        return false;
    }

    pthread_mutex_lock(&s_runtime_lock);
    if (s_allocations[slot] == &s_reallocation_marker) {
        finished = true;
        for (size_t i = 0; i < FAKE_ALLOCATION_TABLE_MAX; ++i) {
            if (i != slot && s_allocations[i] == ptr) {
                finished = false;
                break;
            }
        }
        if (finished) {
            s_allocations[slot] = ptr;
        }
    }
    pthread_mutex_unlock(&s_runtime_lock);
    return finished;
}

bool fake_runtime_track_free(void *ptr)
{
    bool released = false;

    if (ptr == NULL) {
        return false;
    }

    pthread_mutex_lock(&s_runtime_lock);
    for (size_t i = 0; i < FAKE_ALLOCATION_TABLE_MAX; ++i) {
        if (s_allocations[i] == ptr) {
            s_allocations[i] = NULL;
            if (g_fake_runtime.outstanding_allocations > 0) {
                g_fake_runtime.outstanding_allocations--;
            }
            released = true;
            break;
        }
    }
    pthread_mutex_unlock(&s_runtime_lock);
    return released;
}

void fake_runtime_resource_acquire(fake_resource_t resource)
{
    pthread_mutex_lock(&s_runtime_lock);
    size_t *count = resource_count(resource);
    if (count != NULL) {
        (*count)++;
    }
    pthread_mutex_unlock(&s_runtime_lock);
}

void fake_runtime_resource_release(fake_resource_t resource)
{
    pthread_mutex_lock(&s_runtime_lock);
    size_t *count = resource_count(resource);
    if (count != NULL && *count > 0) {
        (*count)--;
    }
    pthread_mutex_unlock(&s_runtime_lock);
}

void fake_runtime_capture_baseline(void)
{
    pthread_mutex_lock(&s_runtime_lock);
    g_fake_runtime.baseline_allocations = g_fake_runtime.outstanding_allocations;
    g_fake_runtime.baseline_mutexes = g_fake_runtime.live_mutexes;
    g_fake_runtime.baseline_semaphores = g_fake_runtime.live_semaphores;
    g_fake_runtime.baseline_threads = g_fake_runtime.live_threads;
    g_fake_runtime.baseline_stream_buffers = g_fake_runtime.live_stream_buffers;
    g_fake_runtime.baseline_rx_buffers = g_fake_runtime.unreleased_rx_buffers;
    g_fake_runtime.baseline_tx_buffers = g_fake_runtime.unsubmitted_tx_buffers;
    pthread_mutex_unlock(&s_runtime_lock);
}

static bool runtime_state_is_clean(const fake_runtime_state_t *state)
{
    return state->outstanding_allocations == state->baseline_allocations &&
           state->live_mutexes == state->baseline_mutexes &&
           state->live_semaphores == state->baseline_semaphores &&
           state->live_threads == state->baseline_threads &&
           state->live_stream_buffers == state->baseline_stream_buffers &&
           state->unreleased_rx_buffers == state->baseline_rx_buffers &&
           state->unsubmitted_tx_buffers == state->baseline_tx_buffers;
}

bool fake_runtime_is_clean(void)
{
    bool clean;

    pthread_mutex_lock(&s_runtime_lock);
    clean = runtime_state_is_clean(&g_fake_runtime);
    pthread_mutex_unlock(&s_runtime_lock);
    return clean;
}

void fake_runtime_assert_clean(void)
{
    fake_runtime_state_t state;
    bool dirty;

    pthread_mutex_lock(&s_runtime_lock);
    state = g_fake_runtime;
    pthread_mutex_unlock(&s_runtime_lock);

    dirty = !runtime_state_is_clean(&state);
    if (dirty) {
        fprintf(stderr, "fake runtime ordered calls (%zu):", state.call_count);
        for (size_t i = 0; i < state.call_count; ++i) {
            fprintf(stderr, " %s", call_name(state.calls[i]));
        }
        fputc('\n', stderr);
    }

    TEST_ASSERT_EQUAL_UINT64_MESSAGE(state.baseline_allocations,
                                     state.outstanding_allocations,
                                     "outstanding Lisa allocations");
    TEST_ASSERT_EQUAL_UINT64_MESSAGE(state.baseline_mutexes,
                                     state.live_mutexes,
                                     "live Lisa mutexes");
    TEST_ASSERT_EQUAL_UINT64_MESSAGE(state.baseline_semaphores,
                                     state.live_semaphores,
                                     "live Lisa semaphores");
    TEST_ASSERT_EQUAL_UINT64_MESSAGE(state.baseline_threads,
                                     state.live_threads,
                                     "live Lisa threads");
    TEST_ASSERT_EQUAL_UINT64_MESSAGE(state.baseline_stream_buffers,
                                     state.live_stream_buffers,
                                     "live stream buffers");
    TEST_ASSERT_EQUAL_UINT64_MESSAGE(state.baseline_rx_buffers,
                                     state.unreleased_rx_buffers,
                                     "unreleased tuner RX buffers");
    TEST_ASSERT_EQUAL_UINT64_MESSAGE(state.baseline_tx_buffers,
                                     state.unsubmitted_tx_buffers,
                                     "unsubmitted tuner TX buffers");
}
