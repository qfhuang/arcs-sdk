#include "fake_card.h"

#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "fake_runtime.h"
#include "unity.h"

#if defined(__APPLE__)
extern int pthread_cond_timedwait_relative_np(
    pthread_cond_t *cond, pthread_mutex_t *mutex,
    const struct timespec *relative_timeout);
#endif

#define FAKE_CARD_CANCEL_POLL_NS 10000000L

typedef struct {
    char name[FAKE_CARD_NAME_MAX];
    acmf_cap_t caps;
    acmf_hw_config_t hw_config;
    acmf_hw_config_t last_set_hw_config;
    int results[FAKE_CARD_SET_CAPTURE_CB_RESULT + 1];
    int16_t read_data[FAKE_CARD_READ_SAMPLES_MAX];
    int read_data_samples;
    int read_data_offset;
    int read_results[FAKE_CARD_READ_RESULTS_MAX];
    int read_results_count;
    int read_results_offset;
    int16_t written_data[FAKE_CARD_WRITE_SAMPLES_MAX];
    int written_samples;
    bool write_overflow;
    int open_calls;
    int close_calls;
    int read_calls;
    int write_calls;
    int get_hw_config_calls;
    int set_hw_config_calls;
    int set_capture_cb_calls;
    int capture_injections;
    int last_read_samples;
    int last_read_timeout_ms;
    int last_write_samples;
    acmf_card_capture_cb_t capture_cb;
    void *capture_cb_ctx;
    size_t capture_callbacks_in_flight;
    fake_card_registration_hook_t registration_hook;
    void *registration_hook_ctx;
    acmf_card_t *registered_card;
} fake_card_state_t;

typedef struct {
    fake_card_t *owner;
    bool initialized;
    bool retiring;
    bool registration_in_flight;
    uint64_t generation;
    pthread_mutex_t mutex;
    pthread_cond_t callback_idle;
    clockid_t callback_clock;
    fake_card_state_t state;
} fake_card_entry_t;

typedef struct {
    fake_card_entry_t *entry;
} fake_card_callback_cleanup_t;

typedef struct {
    fake_card_entry_t *entry;
    fake_card_t *owner;
    uint64_t generation;
} fake_card_registration_cleanup_t;

static pthread_mutex_t s_registry_mutex = PTHREAD_MUTEX_INITIALIZER;
static fake_card_entry_t s_registry[FAKE_CARD_REGISTRY_MAX];

static int init_callback_condition(fake_card_entry_t *entry)
{
    pthread_condattr_t attr;
    int ret = pthread_condattr_init(&attr);

    if (ret != 0) {
        return ret;
    }
    entry->callback_clock = CLOCK_MONOTONIC;
#if !defined(__APPLE__)
    ret = pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    if (ret != 0) {
        pthread_condattr_destroy(&attr);
        return ret;
    }
#endif
    ret = pthread_cond_init(&entry->callback_idle, &attr);
    pthread_condattr_destroy(&attr);
    return ret;
}

static bool make_monotonic_deadline(clockid_t clock_id,
                                    struct timespec *deadline,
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
static bool monotonic_remaining(clockid_t clock_id,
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

static fake_card_entry_t *lock_card(fake_card_t *card, bool create)
{
    fake_card_entry_t *entry = NULL;
    fake_card_entry_t *empty = NULL;

    if (card == NULL || pthread_mutex_lock(&s_registry_mutex) != 0) {
        return NULL;
    }
    for (size_t i = 0; i < FAKE_CARD_REGISTRY_MAX; ++i) {
        if (s_registry[i].owner == card) {
            entry = &s_registry[i];
            break;
        }
        if (empty == NULL && s_registry[i].owner == NULL) {
            empty = &s_registry[i];
        }
    }

    if (entry == NULL && create && empty != NULL) {
        entry = empty;
        if (!entry->initialized) {
            if (pthread_mutex_init(&entry->mutex, NULL) != 0) {
                entry = NULL;
            } else if (init_callback_condition(entry) != 0) {
                pthread_mutex_destroy(&entry->mutex);
                entry = NULL;
            } else {
                empty->initialized = true;
            }
        }
        if (entry != NULL) {
            entry->owner = card;
        }
    }

    if (entry != NULL && pthread_mutex_lock(&entry->mutex) != 0) {
        if (entry->owner == card && entry == empty) {
            entry->owner = NULL;
        }
        entry = NULL;
    }
    if (entry != NULL && entry->retiring) {
        pthread_mutex_unlock(&entry->mutex);
        entry = NULL;
    }
    pthread_mutex_unlock(&s_registry_mutex);
    return entry;
}

static fake_card_entry_t *lock_card_for_wait(fake_card_t *card)
{
    fake_card_entry_t *entry = NULL;

    if (card == NULL || pthread_mutex_lock(&s_registry_mutex) != 0) {
        return NULL;
    }
    for (size_t i = 0; i < FAKE_CARD_REGISTRY_MAX; ++i) {
        if (s_registry[i].owner == card) {
            entry = &s_registry[i];
            break;
        }
    }
    if (entry != NULL && pthread_mutex_lock(&entry->mutex) != 0) {
        entry = NULL;
    }
    pthread_mutex_unlock(&s_registry_mutex);
    return entry;
}

static void unlock_card(fake_card_entry_t *entry)
{
    pthread_mutex_unlock(&entry->mutex);
}

static void unlock_card_on_cancel(void *arg)
{
    fake_card_entry_t *entry = arg;

    if (pthread_mutex_unlock(&entry->mutex) != 0) {
        abort();
    }
}

static bool wait_callbacks_idle_locked(fake_card_entry_t *entry,
                                       uint32_t timeout_ms)
{
    struct timespec deadline;
    int ret;
    bool idle = false;
    bool wait_failed = false;

    if (entry->state.capture_callbacks_in_flight == 0) {
        return true;
    }
    if (timeout_ms == 0 ||
        !make_monotonic_deadline(entry->callback_clock, &deadline,
                                 timeout_ms)) {
        return false;
    }
    pthread_cleanup_push(unlock_card_on_cancel, entry);
    while (entry->state.capture_callbacks_in_flight > 0 && !wait_failed) {
#if defined(__APPLE__)
        struct timespec remaining;
        if (!monotonic_remaining(entry->callback_clock, &deadline,
                                 &remaining) ||
            (remaining.tv_sec == 0 && remaining.tv_nsec == 0)) {
            wait_failed = true;
            break;
        }
        if (remaining.tv_sec > 0 ||
            remaining.tv_nsec > FAKE_CARD_CANCEL_POLL_NS) {
            remaining.tv_sec = 0;
            remaining.tv_nsec = FAKE_CARD_CANCEL_POLL_NS;
        }
        pthread_testcancel();
        ret = pthread_cond_timedwait_relative_np(
            &entry->callback_idle, &entry->mutex, &remaining);
#else
        ret = pthread_cond_timedwait(&entry->callback_idle, &entry->mutex,
                                     &deadline);
#endif
        if (ret != 0 && ret != ETIMEDOUT) {
            wait_failed = true;
            break;
        }
        if (ret == ETIMEDOUT) {
#if defined(__APPLE__)
            pthread_testcancel();
            continue;
#else
            break;
#endif
        }
    }
    idle = entry->state.capture_callbacks_in_flight == 0;
    pthread_cleanup_pop(0);
    return !wait_failed && idle;
}

static int min_int(int left, int right)
{
    return left < right ? left : right;
}

static int *result_slot(fake_card_state_t *state,
                        fake_card_result_t operation)
{
    if (operation < FAKE_CARD_OPEN_RESULT ||
        operation > FAKE_CARD_SET_CAPTURE_CB_RESULT) {
        return NULL;
    }
    return &state->results[operation];
}

static int fake_card_open_op(void *ctx)
{
    fake_card_entry_t *entry = lock_card(ctx, false);
    int result;

    fake_runtime_record(FAKE_CALL_CARD_OPEN);
    if (entry == NULL) {
        return -ENODEV;
    }
    entry->state.open_calls++;
    result = entry->state.results[FAKE_CARD_OPEN_RESULT];
    unlock_card(entry);
    return result;
}

static void fake_card_close_op(void *ctx)
{
    fake_card_entry_t *entry = lock_card(ctx, false);

    fake_runtime_record(FAKE_CALL_CARD_CLOSE);
    if (entry != NULL) {
        entry->state.close_calls++;
        unlock_card(entry);
    }
}

static int fake_card_write_op(void *ctx, const int16_t *data, int samples)
{
    fake_card_entry_t *entry = lock_card(ctx, false);
    int configured;
    int desired;
    int capacity;
    int copied;

    fake_runtime_record(FAKE_CALL_CARD_WRITE);
    if (entry == NULL) {
        return -ENODEV;
    }
    entry->state.write_calls++;
    entry->state.last_write_samples = samples;
    configured = entry->state.results[FAKE_CARD_WRITE_RESULT];
    if (configured != FAKE_CARD_RESULT_AUTO && configured < 0) {
        unlock_card(entry);
        return configured;
    }
    if (samples < 0 || (samples > 0 && data == NULL)) {
        unlock_card(entry);
        return -EINVAL;
    }

    desired = configured == FAKE_CARD_RESULT_AUTO ? samples : configured;
    desired = min_int(desired, samples);
    capacity = FAKE_CARD_WRITE_SAMPLES_MAX - entry->state.written_samples;
    copied = min_int(desired, capacity);
    if (copied > 0) {
        memcpy(&entry->state.written_data[entry->state.written_samples], data,
               (size_t)copied * sizeof(data[0]));
        entry->state.written_samples += copied;
    }
    if (desired > capacity) {
        entry->state.write_overflow = true;
    }
    unlock_card(entry);
    return copied;
}

static int fake_card_read_op(void *ctx, int16_t *buf, int samples,
                             int timeout_ms)
{
    fake_card_entry_t *entry = lock_card(ctx, false);
    int configured;
    int desired;
    int available;
    int copied;

    fake_runtime_record(FAKE_CALL_CARD_READ);
    if (entry == NULL) {
        return -ENODEV;
    }
    entry->state.read_calls++;
    entry->state.last_read_samples = samples;
    entry->state.last_read_timeout_ms = timeout_ms;
    if (entry->state.read_results_offset < entry->state.read_results_count) {
        configured = entry->state.read_results[entry->state.read_results_offset++];
    } else {
        configured = entry->state.results[FAKE_CARD_READ_RESULT];
    }
    if (configured != FAKE_CARD_RESULT_AUTO && configured < 0) {
        unlock_card(entry);
        return configured;
    }
    if (samples < 0 || (samples > 0 && buf == NULL)) {
        unlock_card(entry);
        return -EINVAL;
    }

    desired = configured == FAKE_CARD_RESULT_AUTO ? samples : configured;
    desired = min_int(desired, samples);
    available = entry->state.read_data_samples - entry->state.read_data_offset;
    copied = min_int(desired, available);
    if (copied > 0) {
        memcpy(buf, &entry->state.read_data[entry->state.read_data_offset],
               (size_t)copied * sizeof(buf[0]));
        entry->state.read_data_offset += copied;
    }
    unlock_card(entry);
    return copied;
}

static int fake_card_get_hw_config_op(void *ctx, acmf_hw_config_t *cfg)
{
    fake_card_entry_t *entry = lock_card(ctx, false);
    int result;

    if (entry == NULL) {
        return -ENODEV;
    }
    entry->state.get_hw_config_calls++;
    result = entry->state.results[FAKE_CARD_GET_HW_CONFIG_RESULT];
    if (result == 0 && cfg != NULL) {
        *cfg = entry->state.hw_config;
    } else if (result == 0) {
        result = -EINVAL;
    }
    unlock_card(entry);
    return result;
}

static int fake_card_set_hw_config_op(void *ctx,
                                      const acmf_hw_config_t *cfg)
{
    fake_card_entry_t *entry = lock_card(ctx, false);
    int result;

    if (entry == NULL) {
        return -ENODEV;
    }
    entry->state.set_hw_config_calls++;
    result = entry->state.results[FAKE_CARD_SET_HW_CONFIG_RESULT];
    if (result == 0 && cfg != NULL) {
        entry->state.last_set_hw_config = *cfg;
        entry->state.hw_config = *cfg;
    } else if (result == 0) {
        result = -EINVAL;
    }
    unlock_card(entry);
    return result;
}

static int fake_card_set_capture_cb_op(void *ctx,
                                       acmf_card_capture_cb_t cb,
                                       void *cb_ctx)
{
    fake_card_entry_t *entry = lock_card(ctx, false);
    int result;

    if (entry == NULL) {
        return -ENODEV;
    }
    entry->state.set_capture_cb_calls++;
    result = entry->state.results[FAKE_CARD_SET_CAPTURE_CB_RESULT];
    if (result != 0) {
        unlock_card(entry);
        return result;
    }

    entry->state.capture_cb = cb;
    entry->state.capture_cb_ctx = cb_ctx;
    unlock_card(entry);
    return 0;
}

static const acmf_ops_t s_fake_card_ops = {
    .open = fake_card_open_op,
    .close = fake_card_close_op,
    .write = fake_card_write_op,
    .read = fake_card_read_op,
    .get_hw_config = fake_card_get_hw_config_op,
    .set_hw_config = fake_card_set_hw_config_op,
    .set_capture_cb = fake_card_set_capture_cb_op,
};

bool fake_card_try_reset(fake_card_t *card, const char *name, acmf_cap_t caps,
                         uint32_t rate, uint8_t channels)
{
    fake_card_entry_t *entry = lock_card(card, true);

    if (entry == NULL) {
        return false;
    }
    if (entry->registration_in_flight ||
        entry->state.capture_callbacks_in_flight > 0 ||
        entry->state.registered_card != NULL) {
        unlock_card(entry);
        return false;
    }
    entry->generation++;
    memset(&entry->state, 0, sizeof(entry->state));
    if (name != NULL) {
        strncpy(entry->state.name, name, sizeof(entry->state.name) - 1);
    }
    entry->state.caps = caps;
    entry->state.hw_config.sample_rate = rate;
    entry->state.hw_config.channels = channels;
    entry->state.hw_config.bits_per_sample = 16;
    entry->state.last_set_hw_config = entry->state.hw_config;
    entry->state.results[FAKE_CARD_READ_RESULT] = FAKE_CARD_RESULT_AUTO;
    entry->state.results[FAKE_CARD_WRITE_RESULT] = FAKE_CARD_RESULT_AUTO;
    unlock_card(entry);
    return true;
}

void fake_card_reset(fake_card_t *card, const char *name, acmf_cap_t caps,
                     uint32_t rate, uint8_t channels)
{
    TEST_ASSERT_TRUE_MESSAGE(
        fake_card_try_reset(card, name, caps, rate, channels),
        "fake card registry full or card lifecycle still active");
}

bool fake_card_deinit(fake_card_t *card)
{
    fake_card_entry_t *entry = NULL;
    uint64_t generation;

    if (card == NULL || pthread_mutex_lock(&s_registry_mutex) != 0) {
        return false;
    }
    for (size_t i = 0; i < FAKE_CARD_REGISTRY_MAX; ++i) {
        if (s_registry[i].owner == card) {
            entry = &s_registry[i];
            break;
        }
    }
    if (entry == NULL || pthread_mutex_lock(&entry->mutex) != 0) {
        pthread_mutex_unlock(&s_registry_mutex);
        return false;
    }
    if (entry->registration_in_flight) {
        pthread_mutex_unlock(&entry->mutex);
        pthread_mutex_unlock(&s_registry_mutex);
        return false;
    }
    if (!entry->retiring) {
        entry->retiring = true;
        entry->generation++;
        entry->state.capture_cb = NULL;
        entry->state.capture_cb_ctx = NULL;
    }
    generation = entry->generation;
    pthread_mutex_unlock(&entry->mutex);
    pthread_mutex_unlock(&s_registry_mutex);

    entry = lock_card_for_wait(card);
    if (entry == NULL) {
        return false;
    }
    bool idle = wait_callbacks_idle_locked(
        entry, FAKE_CARD_CALLBACK_WATCHDOG_MS);
    pthread_mutex_unlock(&entry->mutex);
    if (!idle) {
        return false;
    }

    if (pthread_mutex_lock(&s_registry_mutex) != 0) {
        return false;
    }
    if (entry->owner != card || pthread_mutex_lock(&entry->mutex) != 0) {
        pthread_mutex_unlock(&s_registry_mutex);
        return false;
    }
    if (!entry->retiring || entry->generation != generation ||
        entry->state.capture_callbacks_in_flight != 0) {
        pthread_mutex_unlock(&entry->mutex);
        pthread_mutex_unlock(&s_registry_mutex);
        return false;
    }
    memset(&entry->state, 0, sizeof(entry->state));
    entry->owner = NULL;
    entry->retiring = false;
    entry->generation++;
    pthread_mutex_unlock(&entry->mutex);
    pthread_mutex_unlock(&s_registry_mutex);
    return true;
}

bool fake_card_wait_callbacks_idle(fake_card_t *card, uint32_t timeout_ms)
{
    fake_card_entry_t *entry = lock_card_for_wait(card);
    bool idle;

    if (entry == NULL) {
        return false;
    }
    idle = wait_callbacks_idle_locked(entry, timeout_ms);
    pthread_mutex_unlock(&entry->mutex);
    return idle;
}

static void clear_registration_pin_on_cancel(void *arg)
{
    fake_card_registration_cleanup_t *cleanup = arg;
    fake_card_entry_t *entry = cleanup->entry;

    if (pthread_mutex_lock(&entry->mutex) != 0) {
        abort();
    }
    if (entry->owner != cleanup->owner ||
        entry->generation != cleanup->generation ||
        !entry->registration_in_flight) {
        abort();
    }
    entry->registration_in_flight = false;
    if (pthread_cond_broadcast(&entry->callback_idle) != 0 ||
        pthread_mutex_unlock(&entry->mutex) != 0) {
        abort();
    }
}

acmf_card_t *fake_card_register(fake_card_t *card, int input_priority,
                                int output_priority)
{
    fake_card_entry_t *entry = lock_card(card, false);
    char name[FAKE_CARD_NAME_MAX];
    acmf_cap_t caps;
    acmf_card_t *registered;
    fake_card_registration_hook_t registration_hook;
    void *registration_hook_ctx;
    fake_card_registration_cleanup_t cleanup;

    if (entry == NULL || entry->state.name[0] == '\0') {
        if (entry != NULL) {
            unlock_card(entry);
        }
        return NULL;
    }
    if (entry->registration_in_flight ||
        entry->state.registered_card != NULL) {
        unlock_card(entry);
        return NULL;
    }
    entry->registration_in_flight = true;
    memcpy(name, entry->state.name, sizeof(name));
    caps = entry->state.caps;
    registration_hook = entry->state.registration_hook;
    registration_hook_ctx = entry->state.registration_hook_ctx;
    cleanup.entry = entry;
    cleanup.owner = card;
    cleanup.generation = entry->generation;
    unlock_card(entry);

    pthread_cleanup_push(clear_registration_pin_on_cancel, &cleanup);
    if (registration_hook != NULL) {
        registration_hook(registration_hook_ctx);
    }
    registered = acmf_card_register(name, caps, input_priority,
                                    output_priority, &s_fake_card_ops, card);
    if (pthread_mutex_lock(&entry->mutex) != 0) {
        abort();
    }
    if (!entry->registration_in_flight || entry->owner != card ||
        entry->retiring || entry->state.registered_card != NULL) {
        abort();
    }
    entry->registration_in_flight = false;
    if (registered != NULL) {
        entry->state.registered_card = registered;
    }
    if (pthread_cond_broadcast(&entry->callback_idle) != 0 ||
        pthread_mutex_unlock(&entry->mutex) != 0) {
        abort();
    }
    pthread_cleanup_pop(0);
    return registered;
}

bool fake_card_set_registration_hook(fake_card_t *card,
                                     fake_card_registration_hook_t hook,
                                     void *ctx)
{
    fake_card_entry_t *entry = lock_card(card, false);

    if (entry == NULL || entry->registration_in_flight ||
        entry->state.registered_card != NULL) {
        if (entry != NULL) {
            unlock_card(entry);
        }
        return false;
    }
    entry->state.registration_hook = hook;
    entry->state.registration_hook_ctx = ctx;
    unlock_card(entry);
    return true;
}

bool fake_card_set_result(fake_card_t *card, fake_card_result_t operation,
                          int result)
{
    fake_card_entry_t *entry = lock_card(card, false);
    int *slot;

    if (entry == NULL) {
        return false;
    }
    slot = result_slot(&entry->state, operation);
    if (slot != NULL) {
        *slot = result;
    }
    unlock_card(entry);
    return slot != NULL;
}

int fake_card_set_read_data(fake_card_t *card, const int16_t *data,
                            int samples)
{
    fake_card_entry_t *entry;
    int copied;

    if (samples < 0 || (samples > 0 && data == NULL)) {
        return -EINVAL;
    }
    entry = lock_card(card, false);
    if (entry == NULL) {
        return -ENODEV;
    }
    copied = min_int(samples, FAKE_CARD_READ_SAMPLES_MAX);
    if (copied > 0) {
        memcpy(entry->state.read_data, data,
               (size_t)copied * sizeof(data[0]));
    }
    entry->state.read_data_samples = copied;
    entry->state.read_data_offset = 0;
    unlock_card(entry);
    return copied;
}

bool fake_card_set_read_results(fake_card_t *card, const int *results,
                                int count)
{
    fake_card_entry_t *entry;

    if (count < 0 || count > FAKE_CARD_READ_RESULTS_MAX ||
        (count > 0 && results == NULL)) {
        return false;
    }
    entry = lock_card(card, false);
    if (entry == NULL) {
        return false;
    }
    if (count > 0) {
        memcpy(entry->state.read_results, results,
               (size_t)count * sizeof(results[0]));
    }
    entry->state.read_results_count = count;
    entry->state.read_results_offset = 0;
    unlock_card(entry);
    return true;
}

bool fake_card_set_hw_config(fake_card_t *card,
                             const acmf_hw_config_t *config)
{
    fake_card_entry_t *entry;

    if (config == NULL) {
        return false;
    }
    entry = lock_card(card, false);
    if (entry == NULL) {
        return false;
    }
    entry->state.hw_config = *config;
    unlock_card(entry);
    return true;
}

bool fake_card_get_snapshot(fake_card_t *card, fake_card_snapshot_t *snapshot)
{
    fake_card_entry_t *entry;

    if (snapshot == NULL) {
        return false;
    }
    entry = lock_card(card, false);
    if (entry == NULL) {
        return false;
    }
    memset(snapshot, 0, sizeof(*snapshot));
    memcpy(snapshot->name, entry->state.name, sizeof(snapshot->name));
    snapshot->caps = entry->state.caps;
    snapshot->hw_config = entry->state.hw_config;
    snapshot->last_set_hw_config = entry->state.last_set_hw_config;
    snapshot->open_result = entry->state.results[FAKE_CARD_OPEN_RESULT];
    snapshot->read_result = entry->state.results[FAKE_CARD_READ_RESULT];
    snapshot->write_result = entry->state.results[FAKE_CARD_WRITE_RESULT];
    snapshot->get_hw_config_result = entry->state.results[FAKE_CARD_GET_HW_CONFIG_RESULT];
    snapshot->set_hw_config_result = entry->state.results[FAKE_CARD_SET_HW_CONFIG_RESULT];
    snapshot->set_capture_cb_result = entry->state.results[FAKE_CARD_SET_CAPTURE_CB_RESULT];
    snapshot->read_data_samples = entry->state.read_data_samples;
    snapshot->read_data_offset = entry->state.read_data_offset;
    snapshot->written_samples = entry->state.written_samples;
    snapshot->write_overflow = entry->state.write_overflow;
    snapshot->open_calls = entry->state.open_calls;
    snapshot->close_calls = entry->state.close_calls;
    snapshot->read_calls = entry->state.read_calls;
    snapshot->write_calls = entry->state.write_calls;
    snapshot->get_hw_config_calls = entry->state.get_hw_config_calls;
    snapshot->set_hw_config_calls = entry->state.set_hw_config_calls;
    snapshot->set_capture_cb_calls = entry->state.set_capture_cb_calls;
    snapshot->capture_injections = entry->state.capture_injections;
    snapshot->last_read_samples = entry->state.last_read_samples;
    snapshot->last_read_timeout_ms = entry->state.last_read_timeout_ms;
    snapshot->last_write_samples = entry->state.last_write_samples;
    snapshot->capture_registered = entry->state.capture_cb != NULL;
    snapshot->capture_callbacks_in_flight = entry->state.capture_callbacks_in_flight;
    snapshot->registration_in_flight = entry->registration_in_flight;
    snapshot->generation = entry->generation;
    snapshot->registered_card = entry->state.registered_card;
    unlock_card(entry);
    return true;
}

int fake_card_copy_written(fake_card_t *card, int16_t *data, int capacity)
{
    fake_card_entry_t *entry;
    int copied;

    if (capacity < 0 || (capacity > 0 && data == NULL)) {
        return -EINVAL;
    }
    entry = lock_card(card, false);
    if (entry == NULL) {
        return -ENODEV;
    }
    copied = min_int(capacity, entry->state.written_samples);
    if (copied > 0) {
        memcpy(data, entry->state.written_data,
               (size_t)copied * sizeof(data[0]));
    }
    unlock_card(entry);
    return copied;
}

static void fake_card_capture_complete(void *arg)
{
    fake_card_callback_cleanup_t *cleanup = arg;
    fake_card_entry_t *entry = cleanup->entry;

    pthread_mutex_lock(&entry->mutex);
    if (entry->state.capture_callbacks_in_flight > 0) {
        entry->state.capture_callbacks_in_flight--;
    }
    if (entry->state.capture_callbacks_in_flight == 0) {
        pthread_cond_broadcast(&entry->callback_idle);
    }
    pthread_mutex_unlock(&entry->mutex);
}

void fake_card_inject_capture(fake_card_t *card, const int16_t *mic,
                              int mic_samples, const int16_t *echo,
                              int echo_samples)
{
    fake_card_entry_t *entry;
    acmf_card_capture_cb_t callback;
    void *callback_ctx;
    acmf_card_capture_event_t event;
    fake_card_callback_cleanup_t cleanup;

    if (mic_samples < 0 || echo_samples < 0 ||
        (mic_samples > 0 && mic == NULL) ||
        (echo_samples > 0 && echo == NULL)) {
        return;
    }
    entry = lock_card(card, false);
    if (entry == NULL || entry->state.capture_cb == NULL) {
        if (entry != NULL) {
            unlock_card(entry);
        }
        return;
    }
    callback = entry->state.capture_cb;
    callback_ctx = entry->state.capture_cb_ctx;
    entry->state.capture_callbacks_in_flight++;
    entry->state.capture_injections++;
    unlock_card(entry);

    event.mic_data = mic;
    event.mic_samples = mic_samples;
    event.echo_data = echo;
    event.echo_samples = echo_samples;
    cleanup.entry = entry;
    pthread_cleanup_push(fake_card_capture_complete, &cleanup);
    callback(&event, callback_ctx);
    pthread_cleanup_pop(1);
}
