/*
 * Copyright (c) 2025, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef BT_AUDIO_ROUTE_H
#define BT_AUDIO_ROUTE_H

#include <stdbool.h>
#include <stdint.h>
#include "av_render.h"
#include "bt_audio_types.h"

void bt_audio_route_init(void);
bool bt_audio_route_is_ready(void);
int bt_audio_route_open(uint32_t timeout_ms);
void bt_audio_route_close(void);
void bt_audio_route_close_fast(void);
void bt_audio_route_close_stack(void);
void bt_audio_route_request_close_stack(void);
bool bt_audio_route_get_format(bt_audio_format_t *format);
const av_render_audio_renderer_ops_t *bt_audio_route_renderer_ops(void);

#endif /* BT_AUDIO_ROUTE_H */
