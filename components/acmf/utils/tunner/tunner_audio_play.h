#ifndef TUNNER_AUDIO_PLAY_H
#define TUNNER_AUDIO_PLAY_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

int tunner_audio_play_init(void);
bool tunner_audio_play_supports_sample_rate(uint32_t sample_rate);
int tunner_audio_play_prepare(uint32_t sample_rate);
int tunner_audio_play_write(const void *data, uint32_t len, uint32_t sample_rate);
int tunner_audio_direct_prepare(uint32_t sample_rate);
int tunner_audio_direct_write(const void *data, uint32_t len, uint32_t sample_rate);
int tunner_audio_play_set_param(const void *param, uint32_t len);
uint32_t tunner_audio_play_get_sample_rate(void);
void tunner_audio_play_pcm_output(char *data, int size);
int tunner_audio_play_stop(void);
/* Stop the current tuner/DAC session before its owner is closed. */
int tunner_audio_play_stop_sync(void);
int tunner_audio_play_drain(uint32_t timeout_ms);
int tunner_audio_play_reset_for_seek(uint32_t fade_ms);
void tunner_audio_play_deinit(void);

#ifdef __cplusplus
}
#endif

#endif
