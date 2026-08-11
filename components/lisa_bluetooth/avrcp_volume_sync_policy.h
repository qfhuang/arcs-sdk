#ifndef AVRCP_VOLUME_SYNC_POLICY_H
#define AVRCP_VOLUME_SYNC_POLICY_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint8_t desired_volume;
    uint8_t in_flight_volume;
    bool pending;
} avrcp_volume_sync_policy_t;

void avrcp_volume_sync_policy_reset(avrcp_volume_sync_policy_t *policy);
bool avrcp_volume_sync_policy_request(avrcp_volume_sync_policy_t *policy,
                                      uint8_t volume, uint8_t *send_volume);
bool avrcp_volume_sync_policy_complete(avrcp_volume_sync_policy_t *policy,
                                       uint8_t *send_volume);
bool avrcp_volume_sync_policy_notification_allowed(
    const avrcp_volume_sync_policy_t *policy);

#endif
