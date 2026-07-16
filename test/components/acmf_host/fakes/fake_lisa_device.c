#include "lisa_device.h"

#include <pthread.h>
#include <string.h>

struct lisa_device {
    unsigned int kind;
};

enum {
    DEVICE_AUDIO,
    DEVICE_I2S,
};

static lisa_device_t s_audio_device = {.kind = DEVICE_AUDIO};
static lisa_device_t s_i2s_device = {.kind = DEVICE_I2S};
static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static fake_lisa_device_snapshot_t s_state;

void fake_lisa_device_reset(void)
{
    pthread_mutex_lock(&s_lock);
    memset(&s_state, 0, sizeof(s_state));
    s_state.audio_present = true;
    s_state.audio_ready = true;
    s_state.i2s_present = true;
    s_state.i2s_ready = true;
    pthread_mutex_unlock(&s_lock);
}

void fake_lisa_device_set_audio(bool present, bool ready)
{
    pthread_mutex_lock(&s_lock);
    s_state.audio_present = present;
    s_state.audio_ready = ready;
    pthread_mutex_unlock(&s_lock);
}

void fake_lisa_device_set_i2s(bool present, bool ready)
{
    pthread_mutex_lock(&s_lock);
    s_state.i2s_present = present;
    s_state.i2s_ready = ready;
    pthread_mutex_unlock(&s_lock);
}

lisa_device_t *lisa_device_get(const char *name)
{
    lisa_device_t *device = NULL;

    pthread_mutex_lock(&s_lock);
    s_state.get_calls++;
    if (name != NULL && strcmp(name, "audio0") == 0 && s_state.audio_present) {
        device = &s_audio_device;
    }
    pthread_mutex_unlock(&s_lock);
    return device;
}

lisa_device_t *i2s_slave_get_device(void)
{
    lisa_device_t *device;

    pthread_mutex_lock(&s_lock);
    s_state.get_calls++;
    device = s_state.i2s_present ? &s_i2s_device : NULL;
    pthread_mutex_unlock(&s_lock);
    return device;
}

bool lisa_device_ready(const lisa_device_t *dev)
{
    bool ready = false;

    pthread_mutex_lock(&s_lock);
    s_state.ready_calls++;
    if (dev == &s_audio_device) {
        ready = s_state.audio_present && s_state.audio_ready;
    } else if (dev == &s_i2s_device) {
        ready = s_state.i2s_present && s_state.i2s_ready;
    }
    pthread_mutex_unlock(&s_lock);
    return ready;
}

void fake_lisa_device_get_snapshot(fake_lisa_device_snapshot_t *snapshot)
{
    if (snapshot == NULL) {
        return;
    }
    pthread_mutex_lock(&s_lock);
    *snapshot = s_state;
    pthread_mutex_unlock(&s_lock);
}
