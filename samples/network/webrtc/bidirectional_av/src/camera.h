/* SPDX-License-Identifier: Apache-2.0 */

#ifndef WEBRTC_CAMERA_H
#define WEBRTC_CAMERA_H

#include <stdint.h>

int webrtc_camera_init(void);
int webrtc_camera_capture_jpeg(const uint8_t **data, uint32_t *size);

#endif /* WEBRTC_CAMERA_H */
