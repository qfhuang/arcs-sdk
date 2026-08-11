#ifndef FAKE_LISA_AUDIO_H
#define FAKE_LISA_AUDIO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lisa_device.h"

#define FAKE_LISA_AUDIO_WRITE_MAX_SAMPLES 8192U
#define FAKE_LISA_AUDIO_OPS_MAX 64U
#define FAKE_LISA_AUDIO_CAPTURE_MAX_BYTES 32768U
#define FAKE_LISA_AUDIO_GAIN_HISTORY_MAX 32U

typedef enum {
    FAKE_LISA_AUDIO_OP_CONFIG,
    FAKE_LISA_AUDIO_OP_START,
    FAKE_LISA_AUDIO_OP_WRITE,
    FAKE_LISA_AUDIO_OP_FLUSH,
    FAKE_LISA_AUDIO_OP_STOP,
    FAKE_LISA_AUDIO_OP_SET_GAIN,
    FAKE_LISA_AUDIO_OP_RECORD_CONFIG,
    FAKE_LISA_AUDIO_OP_RECORD_SET_CHANNEL_GAIN,
    FAKE_LISA_AUDIO_OP_CALLBACK_REGISTER,
    FAKE_LISA_AUDIO_OP_RECORD_START,
    FAKE_LISA_AUDIO_OP_PHASE_COMPENSATION,
    FAKE_LISA_AUDIO_OP_RECORD_STOP,
    FAKE_LISA_AUDIO_OP_CALLBACK_UNREGISTER,
} fake_lisa_audio_op_t;

typedef enum {
    LISA_AUDIO_STATUS_IDLE = 0,
    LISA_AUDIO_STATUS_RUNNING,
    LISA_AUDIO_STATUS_PAUSED,
    LISA_AUDIO_STATUS_ERROR,
} lisa_audio_status_t;

typedef enum {
    LISA_AUDIO_RATE_8K = 8000,
    LISA_AUDIO_RATE_16K = 16000,
    LISA_AUDIO_RATE_24K = 24000,
    LISA_AUDIO_RATE_32K = 32000,
    LISA_AUDIO_RATE_48K = 48000,
    LISA_AUDIO_RATE_96K = 96000,
} lisa_audio_rate_t;

typedef enum {
    LISA_AUDIO_CH_LEFT = 0x01,
    LISA_AUDIO_CH_RIGHT = 0x02,
    LISA_AUDIO_CH_STEREO = 0x03,
} lisa_audio_channel_t;

typedef enum {
    LISA_AUDIO_BIT_16 = 2,
    LISA_AUDIO_BIT_24 = 3,
    LISA_AUDIO_BIT_32 = 4,
} lisa_audio_bits_t;

typedef struct {
    lisa_audio_rate_t sample_rate;
    lisa_audio_channel_t channels;
    lisa_audio_bits_t sample_bits;
} lisa_audio_format_t;

typedef struct {
    int8_t analog_gain;
    int8_t digital_gain;
} lisa_audio_gain_t;

typedef struct {
    lisa_audio_gain_t left;
    lisa_audio_gain_t right;
} lisa_audio_record_channel_gain_t;

typedef struct {
    lisa_audio_format_t format;
    lisa_audio_gain_t gain;
    uint8_t buffer_count;
    uint16_t buffer_samples;
} lisa_audio_play_config_t;

typedef struct {
    lisa_audio_format_t format;
    lisa_audio_gain_t gain;
    bool enable_hpf;
    bool differential_input;
} lisa_audio_record_config_t;

typedef struct {
    const void *record_buffer;
    const void *echo_buffer;
    uint32_t record_samples;
    uint32_t echo_samples;
} lisa_audio_event_t;

typedef struct {
    uint16_t record_skip_samples;
    uint16_t echo_skip_samples;
} lisa_audio_phase_compensation_t;

typedef void (*lisa_audio_callback_t)(const lisa_audio_event_t *event,
                                      void *user_data);

typedef enum {
    LISA_AUDIO_IOCTL_PLAY_START = 0x20,
    LISA_AUDIO_IOCTL_PLAY_STOP = 0x21,
    LISA_AUDIO_IOCTL_PLAY_GET_STATUS = 0x23,
} lisa_audio_ioctl_cmd_t;

typedef struct {
    unsigned int register_calls;
    unsigned int unregister_calls;
    unsigned int status_calls;
    unsigned int config_calls;
    unsigned int start_calls;
    unsigned int stop_calls;
    unsigned int write_calls;
    unsigned int flush_calls;
    unsigned int set_gain_calls;
    unsigned int record_config_calls;
    unsigned int record_channel_gain_calls;
    unsigned int record_start_calls;
    unsigned int record_stop_calls;
    unsigned int phase_calls;
    bool callback_registered;
    bool playback_started;
    bool record_started;
    lisa_audio_status_t status;
    lisa_audio_play_config_t config;
    lisa_audio_gain_t gain_history[FAKE_LISA_AUDIO_GAIN_HISTORY_MAX];
    lisa_audio_record_config_t record_config;
    lisa_audio_record_channel_gain_t record_channel_gain;
    lisa_audio_phase_compensation_t phase;
    uint32_t write_samples;
    size_t write_bytes;
    int16_t write_data[FAKE_LISA_AUDIO_WRITE_MAX_SAMPLES];
    size_t write_lengths[FAKE_LISA_AUDIO_OPS_MAX];
    uint8_t written_data[FAKE_LISA_AUDIO_CAPTURE_MAX_BYTES];
    size_t written_bytes;
    bool capture_overflow;
    bool write_overflow;
    fake_lisa_audio_op_t ops[FAKE_LISA_AUDIO_OPS_MAX];
    size_t op_count;
} fake_lisa_audio_snapshot_t;

int lisa_audio_register_callback(lisa_device_t *dev,
                                 lisa_audio_callback_t callback,
                                 void *user_data);
int lisa_audio_unregister_callback(lisa_device_t *dev,
                                   lisa_audio_callback_t callback);
int lisa_audio_record_config(lisa_device_t *dev,
                             const lisa_audio_record_config_t *config);
int lisa_audio_record_set_channel_gain(
    lisa_device_t *dev,
    const lisa_audio_record_channel_gain_t *gain);
int lisa_audio_record_start(lisa_device_t *dev);
int lisa_audio_record_stop(lisa_device_t *dev);
int lisa_audio_set_phase_compensation(
    lisa_device_t *dev,
    const lisa_audio_phase_compensation_t *compensation);
int lisa_audio_play_config(lisa_device_t *dev,
                           const lisa_audio_play_config_t *config);
int lisa_audio_play_start(lisa_device_t *dev);
int lisa_audio_play_stop(lisa_device_t *dev);
int lisa_audio_play_set_gain(lisa_device_t *dev,
                             const lisa_audio_gain_t *gain);
int lisa_audio_play_write(lisa_device_t *dev, const void *buffer,
                          uint32_t samples);
int lisa_audio_play_flush(lisa_device_t *dev);
int lisa_audio_ioctl(lisa_device_t *dev, uint8_t cmd, void *arg);

void fake_lisa_audio_reset(void);
void fake_lisa_audio_set_register_result(int result);
void fake_lisa_audio_set_unregister_result(int result);
void fake_lisa_audio_set_record_config_result(int result);
void fake_lisa_audio_set_record_channel_gain_result(int result);
void fake_lisa_audio_set_record_start_result(int result);
void fake_lisa_audio_set_record_stop_result(int result);
void fake_lisa_audio_set_phase_result(int result);
void fake_lisa_audio_set_status(lisa_audio_status_t status, int result);
void fake_lisa_audio_set_config_result(int result);
void fake_lisa_audio_set_start_result(int result);
void fake_lisa_audio_set_stop_result(int result);
void fake_lisa_audio_set_gain_result(int result);
void fake_lisa_audio_set_write_result(int result);
void fake_lisa_audio_set_flush_result(int result);
bool fake_lisa_audio_deliver(const int16_t *record, uint32_t record_samples,
                             const int16_t *echo, uint32_t echo_samples);
bool fake_lisa_audio_wait_callbacks_idle(unsigned int timeout_ms);
void fake_lisa_audio_clear_callback(void);
void fake_lisa_audio_get_snapshot(fake_lisa_audio_snapshot_t *snapshot);

#endif
