/*
 * Copyright (c) 2026 Anhui Listenai Co., Ltd.
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef THINKER_AUDIO_DENOISE_HEAP_H
#define THINKER_AUDIO_DENOISE_HEAP_H

#include "sysheap.h"

#define pvPortMalloc(size) exram_malloc(8U, (size))
#define vPortFree(pointer) exram_free((pointer))

#endif
