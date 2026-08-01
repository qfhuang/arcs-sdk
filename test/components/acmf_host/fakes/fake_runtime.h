#ifndef FAKE_RUNTIME_H
#define FAKE_RUNTIME_H

#include <stdbool.h>
#include <stddef.h>

#define FAKE_CALL_HISTORY_MAX 512

typedef enum {
    FAKE_CALL_NONE = 0,
    FAKE_CALL_CARD_OPEN,
    FAKE_CALL_CARD_CLOSE,
    FAKE_CALL_CARD_READ,
    FAKE_CALL_CARD_WRITE,
    FAKE_CALL_AUDIO_CONFIG,
    FAKE_CALL_AUDIO_START,
    FAKE_CALL_AUDIO_STOP,
    FAKE_CALL_AUDIO_WRITE,
    FAKE_CALL_I2S_READ,
    FAKE_CALL_I2S_WRITE,
    FAKE_CALL_BT_OPEN,
    FAKE_CALL_BT_CLOSE,
    FAKE_CALL_BT_WRITE,
    FAKE_CALL_BT_DRAIN,
    FAKE_CALL_TUNER_INIT,
    FAKE_CALL_TUNER_START,
    FAKE_CALL_TUNER_STOP,
    FAKE_CALL_TUNER_TX_SUBMIT,
    FAKE_CALL_TUNER_RX_RELEASE,
    FAKE_CALL_TUNER_CLEANUP,
    FAKE_CALL_TUNER_ENABLE,
    FAKE_CALL_TUNER_SET_SAMPLERATE,
    FAKE_CALL_TUNER_SET_PARAM,
    FAKE_CALL_TUNER_SET_LIMITER,
    FAKE_CALL_TUNER_SET_VOLUME,
    FAKE_CALL_TUNER_ADD_CALLBACK,
    FAKE_CALL_TUNER_REMOVE_CALLBACK,
    FAKE_CALL_TUNER_STREAM_ENABLE,
    FAKE_CALL_TUNER_STREAM_DISABLE,
    FAKE_CALL_TUNER_TX_ALLOC,
    FAKE_CALL_TUNER_STREAM_KICK,
    FAKE_CALL_TUNER_RX_GET,
} fake_call_t;

typedef struct {
    fake_call_t calls[FAKE_CALL_HISTORY_MAX];
    size_t call_count;
    int fail_alloc_index;
    int allocation_attempts;
    size_t outstanding_allocations;
    size_t live_mutexes;
    size_t live_semaphores;
    size_t live_threads;
    size_t live_stream_buffers;
    size_t unreleased_rx_buffers;
    size_t unsubmitted_tx_buffers;
    size_t baseline_allocations;
    size_t baseline_mutexes;
    size_t baseline_semaphores;
    size_t baseline_threads;
    size_t baseline_stream_buffers;
    size_t baseline_rx_buffers;
    size_t baseline_tx_buffers;
} fake_runtime_state_t;

typedef enum {
    FAKE_RESOURCE_MUTEX,
    FAKE_RESOURCE_SEMAPHORE,
    FAKE_RESOURCE_THREAD,
    FAKE_RESOURCE_STREAM_BUFFER,
    FAKE_RESOURCE_RX_BUFFER,
    FAKE_RESOURCE_TX_BUFFER,
} fake_resource_t;

extern fake_runtime_state_t g_fake_runtime;

void fake_runtime_reset(void);
void fake_runtime_record(fake_call_t call);
void fake_runtime_set_inside_interrupt(bool inside_interrupt);
void fake_runtime_fail_mutex_lock(int lock_index);
bool fake_runtime_mutex_lock_should_fail(void);
void fake_runtime_block_next_mutex_delete(void);
bool fake_runtime_wait_mutex_delete_blocked(unsigned int timeout_ms);
void fake_runtime_release_mutex_delete(void);
bool fake_runtime_mutex_delete_begin(const void *mutex);
unsigned int fake_runtime_mutex_delete_calls(void);
unsigned int fake_runtime_duplicate_mutex_delete_calls(void);

/* N is one-based among allocation attempts following this call. */
void fake_runtime_fail_allocation(int allocation_index);
void fake_runtime_capture_baseline(void);
bool fake_runtime_is_clean(void);
void fake_runtime_assert_clean(void);

bool fake_runtime_allocation_should_fail(void);
bool fake_runtime_is_allocation_tracked(const void *ptr);
bool fake_runtime_track_allocation(void *ptr);
bool fake_runtime_replace_allocation(void *old_ptr, void *new_ptr);
bool fake_runtime_reserve_reallocation(void *ptr, size_t *slot);
bool fake_runtime_finish_reallocation(size_t slot, void *ptr);
bool fake_runtime_track_free(void *ptr);
void fake_runtime_resource_acquire(fake_resource_t resource);
void fake_runtime_resource_release(fake_resource_t resource);

#endif
