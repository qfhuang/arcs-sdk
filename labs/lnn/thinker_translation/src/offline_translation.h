/*
 * Copyright (c) 2026 Anhui Listenai Co., Ltd.
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stddef.h>

int offline_translation_init(void);

int offline_translation_translate(const char *sentence, char *result, size_t result_size);

int offline_translation_deinit(void);
