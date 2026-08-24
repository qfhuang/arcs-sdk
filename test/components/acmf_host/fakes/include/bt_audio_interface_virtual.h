#ifndef FAKE_BT_AUDIO_INTERFACE_VIRTUAL_H
#define FAKE_BT_AUDIO_INTERFACE_VIRTUAL_H

#include "bt_audio_types.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    VINTF_PROFILE_PLAYBACK = 0,
    VINTF_PROFILE_CAPTURE = 1,
} vintf_profile_type_t;

typedef void (*vintf_open_complete_callback_t)(bt_audio_format_t format,
                                               void *user_data);
typedef void (*bt_audio_capture_callback_t)(const void *buffer, size_t size,
                                            void *user_data);

typedef struct {
    vintf_profile_type_t type;
    vintf_open_complete_callback_t open_complete_callback;
    void *open_user_data;
    bt_audio_capture_callback_t audio_data_callback;
    void *user_data;
} vintf_open_info_t;

bt_audio_error_t vintf_init(void);
bt_audio_error_t vintf_deinit(void);
bt_audio_error_t vintf_profile_open(vintf_open_info_t *info);
bt_audio_error_t vintf_profile_close(void);
bt_audio_error_t vintf_profile_close_with_timeout(uint32_t timeout_ms);
bool vintf_profile_is_opened(void);
bt_audio_error_t vintf_profile_abort_open(uint32_t timeout_ms);
int vintf_playback_write(const void *buffer, size_t size);
bt_audio_error_t vintf_playback_drain(uint32_t timeout_ms);
bt_audio_error_t vintf_playback_discard(uint32_t timeout_ms);
bt_audio_error_t bt_vintf_set_encode_mode(bool encode_pcm);
bt_audio_error_t bt_vintf_set_frame_params(uint32_t frame_duration_us,
                                           size_t frame_size_bytes);
bt_audio_error_t vintf_set_volume(uint8_t volume);
bt_audio_error_t vintf_get_volume(uint8_t *volume);

#define FAKE_BT_WRITE_MAX_BYTES 4096U

typedef struct {
    unsigned int open_calls;
    unsigned int close_calls;
    unsigned int abort_calls;
    unsigned int write_calls;
    unsigned int drain_calls;
    unsigned int discard_calls;
    unsigned int encode_mode_calls;
    unsigned int set_volume_calls;
    vintf_profile_type_t profile;
    bool profile_open;
    bool auto_complete;
    bool encode_pcm;
    uint8_t current_volume;
    size_t write_size;
    uint8_t write_data[FAKE_BT_WRITE_MAX_BYTES];
    uint32_t drain_timeout_ms;
    uint32_t discard_timeout_ms;
    uint32_t abort_timeout_ms;
    unsigned int callbacks_inflight;
    bool open_callback_registered;
    bool capture_callback_registered;
    void *capture_user_data;
} fake_bt_snapshot_t;

void fake_bt_reset(void);
void fake_bt_complete_open(uint32_t sample_rate, uint8_t channels);
void fake_bt_complete_stale_open(uint32_t sample_rate, uint8_t channels);
void fake_bt_inject_hfp(const int16_t *samples, size_t sample_count);
void fake_bt_set_open_result(int result);
void fake_bt_set_next_open_result(int result);
void fake_bt_set_write_result(int result);
void fake_bt_set_drain_result(int result);
void fake_bt_set_discard_result(int result);
void fake_bt_set_encode_result(int result);
void fake_bt_set_abort_result(int result);
void fake_bt_set_auto_complete(bool enabled);
void fake_bt_set_block_open(bool enabled);
void fake_bt_set_block_write(bool enabled);
void fake_bt_set_auto_format(uint32_t sample_rate, uint8_t channels);
bool fake_bt_get_snapshot(fake_bt_snapshot_t *snapshot);
bool fake_bt_wait_for_open_calls(unsigned int count, uint32_t timeout_ms);
bool fake_bt_wait_for_open_blocked(uint32_t timeout_ms);
bool fake_bt_wait_for_write_blocked(uint32_t timeout_ms);
bool fake_bt_disable_callbacks_and_wait(uint32_t timeout_ms);

#ifdef __cplusplus
}
#endif

#endif
