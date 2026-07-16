#include "fake_acomp_tuner.h"

#include <pthread.h>
#include <stdint.h>
#include <string.h>

#include "fake_runtime.h"

#define FAKE_ACOMP_BUFFER_POOL_SIZE 16U
#define FAKE_ACOMP_CALLBACK_MAX 8U
#define FAKE_ACOMP_DEFAULT_TX_BUFFER_SIZE 2560U

typedef enum {
    FAKE_BUFFER_FREE = 0,
    FAKE_BUFFER_TX_ALLOCATED,
    FAKE_BUFFER_RX_QUEUED,
    FAKE_BUFFER_RX_CHECKED_OUT,
} fake_buffer_state_t;

typedef struct {
    fake_buffer_state_t state;
    bool ever_allocated;
    int channel;
    uint16_t descriptor;
    uint32_t length;
    uint64_t sequence;
    uint8_t data[FAKE_ACOMP_BUFFER_SNAPSHOT_MAX];
} fake_buffer_slot_t;

typedef struct {
    bool used;
    uint32_t events;
    tuner_event_cb_t callback;
    void *priv;
} fake_callback_slot_t;

static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static fake_acomp_tuner_state_t s_state;
static int s_results[FAKE_ACOMP_OP_COUNT];
static unsigned s_fail_on_call[FAKE_ACOMP_OP_COUNT];
static int s_fail_on_call_result[FAKE_ACOMP_OP_COUNT];
static uint32_t s_tx_buffer_size = FAKE_ACOMP_DEFAULT_TX_BUFFER_SIZE;
static uint64_t s_rx_sequence;
static fake_buffer_slot_t s_tx_pool[FAKE_ACOMP_BUFFER_POOL_SIZE];
static fake_buffer_slot_t s_rx_pool[FAKE_ACOMP_BUFFER_POOL_SIZE];
static fake_callback_slot_t s_callbacks[FAKE_ACOMP_CALLBACK_MAX];

static fake_call_t runtime_call(fake_acomp_tuner_operation_t operation)
{
    switch (operation) {
    case FAKE_ACOMP_OP_INIT:
        return FAKE_CALL_TUNER_INIT;
    case FAKE_ACOMP_OP_START:
        return FAKE_CALL_TUNER_START;
    case FAKE_ACOMP_OP_STOP:
        return FAKE_CALL_TUNER_STOP;
    case FAKE_ACOMP_OP_CLEANUP:
        return FAKE_CALL_TUNER_CLEANUP;
    case FAKE_ACOMP_OP_ENABLE:
        return FAKE_CALL_TUNER_ENABLE;
    case FAKE_ACOMP_OP_SET_SAMPLERATE:
        return FAKE_CALL_TUNER_SET_SAMPLERATE;
    case FAKE_ACOMP_OP_SET_PARAM:
        return FAKE_CALL_TUNER_SET_PARAM;
    case FAKE_ACOMP_OP_SET_LIMITER:
        return FAKE_CALL_TUNER_SET_LIMITER;
    case FAKE_ACOMP_OP_SET_VOLUME:
        return FAKE_CALL_TUNER_SET_VOLUME;
    case FAKE_ACOMP_OP_ADD_CALLBACK:
        return FAKE_CALL_TUNER_ADD_CALLBACK;
    case FAKE_ACOMP_OP_REMOVE_CALLBACK:
        return FAKE_CALL_TUNER_REMOVE_CALLBACK;
    case FAKE_ACOMP_OP_STREAM_ENABLE:
        return FAKE_CALL_TUNER_STREAM_ENABLE;
    case FAKE_ACOMP_OP_STREAM_DISABLE:
        return FAKE_CALL_TUNER_STREAM_DISABLE;
    case FAKE_ACOMP_OP_TX_ALLOC:
        return FAKE_CALL_TUNER_TX_ALLOC;
    case FAKE_ACOMP_OP_TX_SUBMIT:
        return FAKE_CALL_TUNER_TX_SUBMIT;
    case FAKE_ACOMP_OP_STREAM_KICK:
        return FAKE_CALL_TUNER_STREAM_KICK;
    case FAKE_ACOMP_OP_RX_GET:
        return FAKE_CALL_TUNER_RX_GET;
    case FAKE_ACOMP_OP_RX_RELEASE:
        return FAKE_CALL_TUNER_RX_RELEASE;
    case FAKE_ACOMP_OP_COUNT:
    default:
        return FAKE_CALL_NONE;
    }
}

static int record_call_locked(fake_acomp_tuner_operation_t operation)
{
    if (operation < FAKE_ACOMP_OP_COUNT) {
        s_state.call_count[operation]++;
        if (s_state.ordered_call_count < FAKE_ACOMP_CALL_HISTORY_MAX) {
            s_state.ordered_calls[s_state.ordered_call_count++] = operation;
        }
        fake_runtime_record(runtime_call(operation));
        if (s_fail_on_call[operation] != 0U &&
            s_state.call_count[operation] == s_fail_on_call[operation]) {
            return s_fail_on_call_result[operation];
        }
        return s_results[operation];
    }
    return -1;
}

static int simple_call(fake_acomp_tuner_operation_t operation)
{
    int result;

    pthread_mutex_lock(&s_lock);
    result = record_call_locked(operation);
    pthread_mutex_unlock(&s_lock);
    return result;
}

void fake_acomp_tuner_reset(void)
{
    pthread_mutex_lock(&s_lock);
    memset(&s_state, 0, sizeof(s_state));
    memset(s_results, 0, sizeof(s_results));
    memset(s_fail_on_call, 0, sizeof(s_fail_on_call));
    memset(s_fail_on_call_result, 0, sizeof(s_fail_on_call_result));
    memset(s_callbacks, 0, sizeof(s_callbacks));
    s_tx_buffer_size = FAKE_ACOMP_DEFAULT_TX_BUFFER_SIZE;
    for (size_t i = 0; i < FAKE_ACOMP_BUFFER_POOL_SIZE; ++i) {
        if (s_rx_pool[i].state == FAKE_BUFFER_RX_QUEUED) {
            memset(&s_rx_pool[i], 0, sizeof(s_rx_pool[i]));
        }
    }
    pthread_mutex_unlock(&s_lock);
}

void fake_acomp_tuner_force_cleanup(void)
{
    size_t checked_out = 0U;
    size_t allocated_tx = 0U;

    pthread_mutex_lock(&s_lock);
    for (size_t i = 0; i < FAKE_ACOMP_BUFFER_POOL_SIZE; ++i) {
        if (s_rx_pool[i].state == FAKE_BUFFER_RX_CHECKED_OUT) {
            checked_out++;
        }
        if (s_tx_pool[i].state == FAKE_BUFFER_TX_ALLOCATED) {
            allocated_tx++;
        }
    }
    memset(s_tx_pool, 0, sizeof(s_tx_pool));
    memset(s_rx_pool, 0, sizeof(s_rx_pool));
    memset(s_callbacks, 0, sizeof(s_callbacks));
    pthread_mutex_unlock(&s_lock);

    for (size_t i = 0; i < checked_out; ++i) {
        fake_runtime_resource_release(FAKE_RESOURCE_RX_BUFFER);
    }
    for (size_t i = 0; i < allocated_tx; ++i) {
        fake_runtime_resource_release(FAKE_RESOURCE_TX_BUFFER);
    }
}

size_t fake_acomp_tuner_release_abandoned_buffers(void)
{
    size_t checked_out = 0U;
    size_t allocated_tx = 0U;

    pthread_mutex_lock(&s_lock);
    for (size_t i = 0; i < FAKE_ACOMP_BUFFER_POOL_SIZE; ++i) {
        if (s_rx_pool[i].state == FAKE_BUFFER_RX_CHECKED_OUT) {
            memset(&s_rx_pool[i], 0, sizeof(s_rx_pool[i]));
            checked_out++;
        }
        if (s_tx_pool[i].state == FAKE_BUFFER_TX_ALLOCATED) {
            memset(&s_tx_pool[i], 0, sizeof(s_tx_pool[i]));
            allocated_tx++;
        }
    }
    pthread_mutex_unlock(&s_lock);
    for (size_t i = 0; i < checked_out; ++i) {
        fake_runtime_resource_release(FAKE_RESOURCE_RX_BUFFER);
    }
    for (size_t i = 0; i < allocated_tx; ++i) {
        fake_runtime_resource_release(FAKE_RESOURCE_TX_BUFFER);
    }
    return checked_out + allocated_tx;
}

void fake_acomp_tuner_set_result(fake_acomp_tuner_operation_t operation,
                                 int result)
{
    if (operation >= FAKE_ACOMP_OP_COUNT) {
        return;
    }
    pthread_mutex_lock(&s_lock);
    s_results[operation] = result;
    pthread_mutex_unlock(&s_lock);
}

void fake_acomp_tuner_fail_on_call(fake_acomp_tuner_operation_t operation,
                                   unsigned nth_call, int result)
{
    if (operation >= FAKE_ACOMP_OP_COUNT) {
        return;
    }
    pthread_mutex_lock(&s_lock);
    s_fail_on_call[operation] = nth_call;
    s_fail_on_call_result[operation] = result;
    pthread_mutex_unlock(&s_lock);
}

void fake_acomp_tuner_set_tx_buffer_size(uint32_t size)
{
    pthread_mutex_lock(&s_lock);
    if (size > 0U && size <= FAKE_ACOMP_BUFFER_SNAPSHOT_MAX) {
        s_tx_buffer_size = size;
    }
    pthread_mutex_unlock(&s_lock);
}

void fake_acomp_tuner_get_state(fake_acomp_tuner_state_t *state)
{
    if (state == NULL) {
        return;
    }
    pthread_mutex_lock(&s_lock);
    s_state.outstanding_tx_buffers = 0U;
    s_state.queued_rx_buffers = 0U;
    s_state.checked_out_rx_buffers = 0U;
    s_state.registered_callbacks = 0U;
    for (size_t i = 0; i < FAKE_ACOMP_BUFFER_POOL_SIZE; ++i) {
        if (s_tx_pool[i].state == FAKE_BUFFER_TX_ALLOCATED) {
            s_state.outstanding_tx_buffers++;
        }
        if (s_rx_pool[i].state == FAKE_BUFFER_RX_QUEUED) {
            s_state.queued_rx_buffers++;
        } else if (s_rx_pool[i].state == FAKE_BUFFER_RX_CHECKED_OUT) {
            s_state.checked_out_rx_buffers++;
        }
    }
    for (size_t i = 0; i < FAKE_ACOMP_CALLBACK_MAX; ++i) {
        if (s_callbacks[i].used) {
            s_state.registered_callbacks++;
        }
    }
    *state = s_state;
    pthread_mutex_unlock(&s_lock);
}

int acomp_tuner_init(void)
{
    return simple_call(FAKE_ACOMP_OP_INIT);
}

int acomp_tuner_start(void)
{
    return simple_call(FAKE_ACOMP_OP_START);
}

int acomp_tuner_stop(void)
{
    return simple_call(FAKE_ACOMP_OP_STOP);
}

int acomp_tuner_cleanup(void)
{
    return simple_call(FAKE_ACOMP_OP_CLEANUP);
}

int acomp_tuner_enable(uint8_t en)
{
    int result;

    pthread_mutex_lock(&s_lock);
    s_state.last_enable = en;
    result = record_call_locked(FAKE_ACOMP_OP_ENABLE);
    pthread_mutex_unlock(&s_lock);
    return result;
}

int acomp_tuner_set_samplerate(float sr)
{
    int result;

    pthread_mutex_lock(&s_lock);
    s_state.last_samplerate = sr;
    result = record_call_locked(FAKE_ACOMP_OP_SET_SAMPLERATE);
    pthread_mutex_unlock(&s_lock);
    return result;
}

static int set_parameter(fake_acomp_tuner_operation_t operation, void *param,
                         uint32_t len)
{
    int result;
    size_t copy_length = len;

    pthread_mutex_lock(&s_lock);
    s_state.last_param_length = len;
    s_state.last_param_pointer = param;
    if (copy_length > sizeof(s_state.last_param)) {
        copy_length = sizeof(s_state.last_param);
    }
    if (param != NULL && copy_length > 0U) {
        memcpy(s_state.last_param, param, copy_length);
    }
    result = record_call_locked(operation);
    pthread_mutex_unlock(&s_lock);
    return result;
}

int acomp_tuner_set_param(void *param, uint32_t len)
{
    return set_parameter(FAKE_ACOMP_OP_SET_PARAM, param, len);
}

int acomp_tuner_set_limiter(void *param, uint32_t len)
{
    return set_parameter(FAKE_ACOMP_OP_SET_LIMITER, param, len);
}

int acomp_tuner_set_volume(float vol)
{
    int result;

    pthread_mutex_lock(&s_lock);
    s_state.last_volume = vol;
    result = record_call_locked(FAKE_ACOMP_OP_SET_VOLUME);
    pthread_mutex_unlock(&s_lock);
    return result;
}

int acomp_tuner_add_callback(uint32_t events, tuner_event_cb_t cb, void *priv)
{
    int result;

    pthread_mutex_lock(&s_lock);
    s_state.last_callback_events = events;
    s_state.last_callback = cb;
    s_state.last_callback_priv = priv;
    result = record_call_locked(FAKE_ACOMP_OP_ADD_CALLBACK);
    if (result == 0 && cb != NULL) {
        result = -1;
        for (size_t i = 0; i < FAKE_ACOMP_CALLBACK_MAX; ++i) {
            if (!s_callbacks[i].used) {
                s_callbacks[i].used = true;
                s_callbacks[i].events = events;
                s_callbacks[i].callback = cb;
                s_callbacks[i].priv = priv;
                result = 0;
                break;
            }
        }
    }
    pthread_mutex_unlock(&s_lock);
    return result;
}

int acomp_tuner_remove_callback(tuner_event_cb_t cb)
{
    int result;

    pthread_mutex_lock(&s_lock);
    s_state.last_removed_callback = cb;
    result = record_call_locked(FAKE_ACOMP_OP_REMOVE_CALLBACK);
    if (result == 0) {
        result = -1;
        for (size_t i = 0; i < FAKE_ACOMP_CALLBACK_MAX; ++i) {
            if (s_callbacks[i].used && s_callbacks[i].callback == cb) {
                memset(&s_callbacks[i], 0, sizeof(s_callbacks[i]));
                result = 0;
                break;
            }
        }
    }
    pthread_mutex_unlock(&s_lock);
    return result;
}

bool fake_acomp_tuner_inject_event(uint32_t event, void *event_data,
                                   uint32_t event_data_len)
{
    fake_callback_slot_t callbacks[FAKE_ACOMP_CALLBACK_MAX];
    bool delivered = false;

    pthread_mutex_lock(&s_lock);
    memcpy(callbacks, s_callbacks, sizeof(callbacks));
    pthread_mutex_unlock(&s_lock);
    for (size_t i = 0; i < FAKE_ACOMP_CALLBACK_MAX; ++i) {
        if (callbacks[i].used && (callbacks[i].events & event) != 0U) {
            callbacks[i].callback(event, event_data, event_data_len,
                                  callbacks[i].priv);
            delivered = true;
        }
    }
    return delivered;
}

int acomp_tuner_stream_ch_enable(int chn,
                                 acomp_stream_chn_create_desc_t *desc)
{
    int result;

    pthread_mutex_lock(&s_lock);
    s_state.last_stream_channel = chn;
    if (desc != NULL) {
        s_state.last_stream_desc = *desc;
        if (desc->cname != NULL) {
            strncpy(s_state.last_stream_name, desc->cname,
                    sizeof(s_state.last_stream_name) - 1U);
            s_state.last_stream_name[sizeof(s_state.last_stream_name) - 1U] = '\0';
            s_state.last_stream_desc.cname = s_state.last_stream_name;
        }
    }
    result = record_call_locked(FAKE_ACOMP_OP_STREAM_ENABLE);
    pthread_mutex_unlock(&s_lock);
    return result;
}

int acomp_tuner_stream_ch_disable(int chn)
{
    int result;

    pthread_mutex_lock(&s_lock);
    s_state.last_stream_channel = chn;
    result = record_call_locked(FAKE_ACOMP_OP_STREAM_DISABLE);
    pthread_mutex_unlock(&s_lock);
    return result;
}

void *acomp_tuner_stream_tx_buffer_alloc(int chn, uint32_t *len,
                                         uint16_t *desc_idx)
{
    void *buffer = NULL;
    int result;

    if (len != NULL) {
        *len = 0U;
    }
    if (desc_idx != NULL) {
        *desc_idx = 0U;
    }
    pthread_mutex_lock(&s_lock);
    s_state.last_tx_alloc_channel = chn;
    result = record_call_locked(FAKE_ACOMP_OP_TX_ALLOC);
    if (result == 0 && len != NULL && desc_idx != NULL) {
        for (size_t i = 0; i < FAKE_ACOMP_BUFFER_POOL_SIZE; ++i) {
            if (s_tx_pool[i].state == FAKE_BUFFER_FREE) {
                s_tx_pool[i].state = FAKE_BUFFER_TX_ALLOCATED;
                s_tx_pool[i].ever_allocated = true;
                s_tx_pool[i].channel = chn;
                s_tx_pool[i].descriptor = (uint16_t)i;
                s_tx_pool[i].length = s_tx_buffer_size;
                *len = s_tx_buffer_size;
                *desc_idx = (uint16_t)i;
                buffer = s_tx_pool[i].data;
                fake_runtime_resource_acquire(FAKE_RESOURCE_TX_BUFFER);
                break;
            }
        }
    }
    pthread_mutex_unlock(&s_lock);
    return buffer;
}

int acomp_tuner_stream_tx_buffer_submit(int chn, void *buffer, uint32_t len,
                                        uint16_t desc_idx)
{
    int result;
    bool valid = false;
    bool submitted = false;
    bool duplicate = false;

    pthread_mutex_lock(&s_lock);
    result = record_call_locked(FAKE_ACOMP_OP_TX_SUBMIT);
    for (size_t i = 0; i < FAKE_ACOMP_BUFFER_POOL_SIZE; ++i) {
        fake_buffer_slot_t *slot = &s_tx_pool[i];

        if (slot->data != buffer) {
            continue;
        }
        if (slot->state == FAKE_BUFFER_TX_ALLOCATED &&
            slot->channel == chn && slot->descriptor == desc_idx &&
            len <= slot->length) {
            size_t copy_length = len;
            bool ever_allocated = slot->ever_allocated;

            s_state.last_tx_channel = chn;
            s_state.last_tx_buffer = buffer;
            s_state.last_tx_descriptor = desc_idx;
            s_state.last_tx_length = len;
            if (copy_length > sizeof(s_state.last_tx_data)) {
                copy_length = sizeof(s_state.last_tx_data);
            }
            memcpy(s_state.last_tx_data, buffer, copy_length);
            valid = true;
            if (result == 0) {
                memset(slot, 0, sizeof(*slot));
                slot->ever_allocated = ever_allocated;
                submitted = true;
            }
        } else if (slot->state == FAKE_BUFFER_FREE && slot->ever_allocated) {
            duplicate = true;
        }
        break;
    }
    if (!valid) {
        if (duplicate) {
            s_state.duplicate_tx_submissions++;
        }
        s_state.invalid_tx_submissions++;
        result = -1;
    }
    pthread_mutex_unlock(&s_lock);
    if (submitted) {
        fake_runtime_resource_release(FAKE_RESOURCE_TX_BUFFER);
    }
    return result;
}

int acomp_tuner_stream_kick(int chn)
{
    int result;

    pthread_mutex_lock(&s_lock);
    s_state.last_stream_channel = chn;
    result = record_call_locked(FAKE_ACOMP_OP_STREAM_KICK);
    pthread_mutex_unlock(&s_lock);
    return result;
}

bool fake_acomp_tuner_inject_rx(int channel, const void *data, uint32_t length,
                                uint16_t descriptor)
{
    bool injected = false;

    if ((data == NULL && length > 0U) ||
        length > FAKE_ACOMP_BUFFER_SNAPSHOT_MAX) {
        return false;
    }
    pthread_mutex_lock(&s_lock);
    for (size_t i = 0; i < FAKE_ACOMP_BUFFER_POOL_SIZE; ++i) {
        if (s_rx_pool[i].state == FAKE_BUFFER_FREE) {
            s_rx_pool[i].state = FAKE_BUFFER_RX_QUEUED;
            s_rx_pool[i].channel = channel;
            s_rx_pool[i].descriptor = descriptor;
            s_rx_pool[i].length = length;
            s_rx_pool[i].sequence = ++s_rx_sequence;
            if (length > 0U) {
                memcpy(s_rx_pool[i].data, data, length);
            }
            injected = true;
            break;
        }
    }
    pthread_mutex_unlock(&s_lock);
    return injected;
}

void *acomp_tuner_stream_rx_buffer_get(int chn, uint32_t *len,
                                       uint16_t *desc_idx)
{
    fake_buffer_slot_t *selected = NULL;
    int result;

    if (len != NULL) {
        *len = 0U;
    }
    if (desc_idx != NULL) {
        *desc_idx = 0U;
    }
    pthread_mutex_lock(&s_lock);
    s_state.last_rx_get_channel = chn;
    result = record_call_locked(FAKE_ACOMP_OP_RX_GET);
    if (result == 0 && len != NULL && desc_idx != NULL) {
        for (size_t i = 0; i < FAKE_ACOMP_BUFFER_POOL_SIZE; ++i) {
            fake_buffer_slot_t *slot = &s_rx_pool[i];

            if (slot->state == FAKE_BUFFER_RX_QUEUED && slot->channel == chn &&
                (selected == NULL || slot->sequence < selected->sequence)) {
                selected = slot;
            }
        }
        if (selected != NULL) {
            selected->state = FAKE_BUFFER_RX_CHECKED_OUT;
            *len = selected->length;
            *desc_idx = selected->descriptor;
            fake_runtime_resource_acquire(FAKE_RESOURCE_RX_BUFFER);
        }
    }
    pthread_mutex_unlock(&s_lock);
    return selected == NULL ? NULL : selected->data;
}

int acomp_tuner_stream_rx_buffer_release(int chn, uint16_t desc_idx,
                                         uint32_t len, void *buffer)
{
    int result;
    bool valid = false;
    bool released = false;
    bool duplicate = false;

    pthread_mutex_lock(&s_lock);
    result = record_call_locked(FAKE_ACOMP_OP_RX_RELEASE);
    for (size_t i = 0; i < FAKE_ACOMP_BUFFER_POOL_SIZE; ++i) {
        fake_buffer_slot_t *slot = &s_rx_pool[i];

        if (slot->data != buffer) {
            continue;
        }
        if (slot->state == FAKE_BUFFER_RX_CHECKED_OUT &&
            slot->channel == chn && slot->descriptor == desc_idx &&
            slot->length == len) {
            s_state.last_rx_channel = chn;
            s_state.last_rx_buffer = buffer;
            s_state.last_rx_descriptor = desc_idx;
            s_state.last_rx_length = len;
            valid = true;
            if (result == 0) {
                memset(slot, 0, sizeof(*slot));
                released = true;
            }
        } else if (slot->state == FAKE_BUFFER_FREE) {
            duplicate = true;
        }
        break;
    }
    if (!valid) {
        if (duplicate) {
            s_state.duplicate_rx_releases++;
        }
        result = -1;
    }
    pthread_mutex_unlock(&s_lock);
    if (released) {
        fake_runtime_resource_release(FAKE_RESOURCE_RX_BUFFER);
    }
    return result;
}
