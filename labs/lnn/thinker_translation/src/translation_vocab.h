/*
 * Copyright (c) 2026 Anhui Listenai Co., Ltd.
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdint.h>

#define TRANSLATION_SOURCE_VOCAB_SIZE (15080U)
#define TRANSLATION_TARGET_VOCAB_SIZE (4362U)

int translation_vocab_init(void);

int translation_vocab_source_id(const char *token, uint16_t *token_id);

const char *translation_vocab_target_token(uint16_t token_id);
