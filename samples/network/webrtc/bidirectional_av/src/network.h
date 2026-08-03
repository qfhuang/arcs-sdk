/* SPDX-License-Identifier: Apache-2.0 */

#ifndef WEBRTC_NETWORK_H
#define WEBRTC_NETWORK_H

#include <stdbool.h>
#include <stdint.h>

int webrtc_network_init(void);
bool webrtc_network_is_ready(void);
int webrtc_network_wait_ready(uint32_t timeout_ms);
int webrtc_network_sync_time(void);

#endif /* WEBRTC_NETWORK_H */
