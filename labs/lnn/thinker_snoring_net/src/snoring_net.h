/*
 * Copyright (c) 2026 Anhui Listenai Co., Ltd.
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

int snoring_net_init(void);

int snoring_net_process(const int8_t *input_data, size_t input_size, const char **result_label, int8_t *result_score);

int snoring_net_deinit(void);
