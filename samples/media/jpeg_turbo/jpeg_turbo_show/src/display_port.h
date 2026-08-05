/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef JPEG_TURBO_SHOW_DISPLAY_PORT_H
#define JPEG_TURBO_SHOW_DISPLAY_PORT_H

#include <stdint.h>

/* Initialize the display implementation selected for the build board. */
int display_port_init(void);

/* Present one decoded RGB565 image. The caller retains ownership of pixels. */
int display_port_show_rgb565(const uint8_t *pixels, uint16_t width, uint16_t height);

#endif
