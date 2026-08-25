/*
 * Copyright (c) 2026 Anhui Listenai Co., Ltd.
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef THINKER_AUDIO_DENOISE_MODEL_H
#define THINKER_AUDIO_DENOISE_MODEL_H

#include <stdint.h>

#define DENOISE_MODEL_FEATURE_COUNT (42U)
#define DENOISE_MODEL_BAND_COUNT    (22U)

int denoise_model_init(void);
int denoise_model_process(const int8_t input[DENOISE_MODEL_FEATURE_COUNT], int8_t output[DENOISE_MODEL_BAND_COUNT]);
int denoise_model_last_error(void);
void denoise_model_reset_error(void);
int denoise_model_deinit(void);

#endif
