#ifndef BT_AUDIO_SEEK_FAKE_LISA_DEVICE_H
#define BT_AUDIO_SEEK_FAKE_LISA_DEVICE_H

typedef struct lisa_device {
    int placeholder;
} lisa_device_t;

lisa_device_t *lisa_device_get(const char *name);

#endif
