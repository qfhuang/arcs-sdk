#include "avrcp_volume_sync_policy.h"

#include <stddef.h>

void avrcp_volume_sync_policy_reset(avrcp_volume_sync_policy_t *policy)
{
    if(policy == NULL)
    {
        return;
    }

    policy->desired_volume = 0;
    policy->in_flight_volume = 0;
    policy->pending = false;
}

bool avrcp_volume_sync_policy_request(avrcp_volume_sync_policy_t *policy,
                                      uint8_t volume, uint8_t *send_volume)
{
    if((policy == NULL) || (send_volume == NULL))
    {
        return false;
    }

    policy->desired_volume = volume & 0x7f;
    if(policy->pending)
    {
        return false;
    }

    policy->in_flight_volume = policy->desired_volume;
    policy->pending = true;
    *send_volume = policy->in_flight_volume;
    return true;
}

bool avrcp_volume_sync_policy_complete(avrcp_volume_sync_policy_t *policy,
                                       uint8_t *send_volume)
{
    if((policy == NULL) || (send_volume == NULL) || !policy->pending)
    {
        return false;
    }

    policy->pending = false;
    if(policy->desired_volume == policy->in_flight_volume)
    {
        return false;
    }

    policy->in_flight_volume = policy->desired_volume;
    policy->pending = true;
    *send_volume = policy->in_flight_volume;
    return true;
}

bool avrcp_volume_sync_policy_notification_allowed(
    const avrcp_volume_sync_policy_t *policy)
{
    return (policy == NULL) || !policy->pending;
}
