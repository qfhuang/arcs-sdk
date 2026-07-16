#include "lisa_i2s.h"

#include <limits.h>
#include <pthread.h>
#include <string.h>

#include "fake_runtime.h"

typedef struct {
    fake_lisa_i2s_snapshot_t snapshot;
    int write_result;
    int read_result;
    uint8_t dma[FAKE_LISA_I2S_DATA_MAX_BYTES];
    size_t dma_bytes;
    bool dma_is_null;
} fake_i2s_state_t;

static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static fake_i2s_state_t s_state;
static _Thread_local uint8_t s_read_dma[FAKE_LISA_I2S_DATA_MAX_BYTES];

void fake_lisa_i2s_reset(void)
{
    pthread_mutex_lock(&s_lock);
    memset(&s_state, 0, sizeof(s_state));
    s_state.write_result = INT_MAX;
    pthread_mutex_unlock(&s_lock);
}

void fake_lisa_i2s_set_write_result(int result)
{
    pthread_mutex_lock(&s_lock);
    s_state.write_result = result;
    pthread_mutex_unlock(&s_lock);
}

void fake_lisa_i2s_set_read_result(int result)
{
    pthread_mutex_lock(&s_lock);
    s_state.read_result = result;
    pthread_mutex_unlock(&s_lock);
}

bool fake_lisa_i2s_set_dma(const void *data, size_t bytes)
{
    if ((data == NULL && bytes != 0) || bytes > sizeof(s_state.dma)) {
        return false;
    }
    pthread_mutex_lock(&s_lock);
    if (bytes != 0) {
        memcpy(s_state.dma, data, bytes);
    }
    s_state.dma_bytes = bytes;
    s_state.dma_is_null = false;
    pthread_mutex_unlock(&s_lock);
    return true;
}

void fake_lisa_i2s_set_dma_null(size_t bytes)
{
    pthread_mutex_lock(&s_lock);
    s_state.dma_bytes = bytes;
    s_state.dma_is_null = true;
    pthread_mutex_unlock(&s_lock);
}

int lisa_i2s_write(lisa_device_t *dev, uint32_t *data, uint32_t cnt,
                   uint32_t timeout_ms)
{
    int result;
    size_t bytes = (size_t)cnt * sizeof(uint32_t);

    if (dev == NULL || data == NULL || cnt == 0) {
        return LISA_DEVICE_ERR_INVALID;
    }
    fake_runtime_record(FAKE_CALL_I2S_WRITE);
    pthread_mutex_lock(&s_lock);
    s_state.snapshot.write_calls++;
    s_state.snapshot.write_words = cnt;
    s_state.snapshot.write_bytes = bytes;
    s_state.snapshot.write_timeout_ms = timeout_ms;
    if (bytes > sizeof(s_state.snapshot.write_data)) {
        s_state.snapshot.write_overflow = true;
        result = LISA_DEVICE_ERR_OVERFLOW;
    } else {
        memcpy(s_state.snapshot.write_data, data, bytes);
        result = s_state.write_result == INT_MAX ? 0 : s_state.write_result;
    }
    pthread_mutex_unlock(&s_lock);
    return result;
}

int lisa_i2s_read(lisa_device_t *dev, uint8_t **data, uint32_t *len,
                  uint32_t timeout_ms)
{
    int result;

    if (dev == NULL || data == NULL || len == NULL) {
        return LISA_DEVICE_ERR_INVALID;
    }
    fake_runtime_record(FAKE_CALL_I2S_READ);
    pthread_mutex_lock(&s_lock);
    s_state.snapshot.read_calls++;
    s_state.snapshot.read_timeout_ms = timeout_ms;
    result = s_state.read_result;
    if (result == 0) {
        if (!s_state.dma_is_null && s_state.dma_bytes != 0) {
            memcpy(s_read_dma, s_state.dma, s_state.dma_bytes);
        }
        *data = s_state.dma_is_null ? NULL : s_read_dma;
        *len = (uint32_t)s_state.dma_bytes;
    }
    pthread_mutex_unlock(&s_lock);
    return result;
}

void fake_lisa_i2s_get_snapshot(fake_lisa_i2s_snapshot_t *snapshot)
{
    if (snapshot == NULL) {
        return;
    }
    pthread_mutex_lock(&s_lock);
    *snapshot = s_state.snapshot;
    pthread_mutex_unlock(&s_lock);
}
