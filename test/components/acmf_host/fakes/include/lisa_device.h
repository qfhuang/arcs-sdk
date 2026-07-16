#ifndef FAKE_LISA_DEVICE_H
#define FAKE_LISA_DEVICE_H

#include <stdbool.h>

#define LISA_DEVICE_OK 0
#define LISA_DEVICE_ERR_INVALID (-1)
#define LISA_DEVICE_ERR_NOT_FOUND (-2)
#define LISA_DEVICE_ERR_NOT_SUPPORT (-6)
#define LISA_DEVICE_ERR_TIMEOUT (-7)
#define LISA_DEVICE_ERR_BUSY (-8)
#define LISA_DEVICE_ERR_NOT_READY (-9)
#define LISA_DEVICE_ERR_IO (-10)
#define LISA_DEVICE_ERR_OVERFLOW (-12)

typedef struct lisa_device lisa_device_t;

typedef struct {
    bool audio_present;
    bool audio_ready;
    bool i2s_present;
    bool i2s_ready;
    unsigned int get_calls;
    unsigned int ready_calls;
} fake_lisa_device_snapshot_t;

lisa_device_t *lisa_device_get(const char *name);
bool lisa_device_ready(const lisa_device_t *dev);
lisa_device_t *i2s_slave_get_device(void);

void fake_lisa_device_reset(void);
void fake_lisa_device_set_audio(bool present, bool ready);
void fake_lisa_device_set_i2s(bool present, bool ready);
void fake_lisa_device_get_snapshot(fake_lisa_device_snapshot_t *snapshot);

#endif
