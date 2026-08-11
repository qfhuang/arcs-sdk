#include <assert.h>
#include <stdbool.h>
#include <stdint.h>

#include "avrcp_volume_sync_policy.h"

static void test_initial_request_starts_one_command(void)
{
    avrcp_volume_sync_policy_t policy;
    uint8_t volume = 0;

    avrcp_volume_sync_policy_reset(&policy);

    assert(avrcp_volume_sync_policy_request(&policy, 76, &volume));
    assert(volume == 76);
    assert(!avrcp_volume_sync_policy_notification_allowed(&policy));
}

static void test_pending_request_coalesces_latest_value(void)
{
    avrcp_volume_sync_policy_t policy;
    uint8_t volume = 0;

    avrcp_volume_sync_policy_reset(&policy);
    assert(avrcp_volume_sync_policy_request(&policy, 76, &volume));
    assert(!avrcp_volume_sync_policy_request(&policy, 85, &volume));
    assert(!avrcp_volume_sync_policy_request(&policy, 102, &volume));

    assert(avrcp_volume_sync_policy_complete(&policy, &volume));
    assert(volume == 102);
    assert(!avrcp_volume_sync_policy_notification_allowed(&policy));

    assert(!avrcp_volume_sync_policy_complete(&policy, &volume));
    assert(avrcp_volume_sync_policy_notification_allowed(&policy));
}

static void test_latest_value_equal_to_in_flight_needs_no_second_command(void)
{
    avrcp_volume_sync_policy_t policy;
    uint8_t volume = 0;

    avrcp_volume_sync_policy_reset(&policy);
    assert(avrcp_volume_sync_policy_request(&policy, 76, &volume));
    assert(!avrcp_volume_sync_policy_request(&policy, 85, &volume));
    assert(!avrcp_volume_sync_policy_request(&policy, 76, &volume));

    assert(!avrcp_volume_sync_policy_complete(&policy, &volume));
    assert(avrcp_volume_sync_policy_notification_allowed(&policy));
}

static void test_submission_failure_advances_to_latest_value(void)
{
    avrcp_volume_sync_policy_t policy;
    uint8_t volume = 0;

    avrcp_volume_sync_policy_reset(&policy);
    assert(avrcp_volume_sync_policy_request(&policy, 76, &volume));
    assert(!avrcp_volume_sync_policy_request(&policy, 85, &volume));

    assert(avrcp_volume_sync_policy_complete(&policy, &volume));
    assert(volume == 85);
}

static void test_reset_clears_pending_state(void)
{
    avrcp_volume_sync_policy_t policy;
    uint8_t volume = 0;

    avrcp_volume_sync_policy_reset(&policy);
    assert(avrcp_volume_sync_policy_request(&policy, 76, &volume));
    avrcp_volume_sync_policy_reset(&policy);

    assert(avrcp_volume_sync_policy_notification_allowed(&policy));
    assert(!avrcp_volume_sync_policy_complete(&policy, &volume));
    assert(avrcp_volume_sync_policy_request(&policy, 34, &volume));
    assert(volume == 34);
}

int main(void)
{
    test_initial_request_starts_one_command();
    test_pending_request_coalesces_latest_value();
    test_latest_value_equal_to_in_flight_needs_no_second_command();
    test_submission_failure_advances_to_latest_value();
    test_reset_clears_pending_state();
    return 0;
}
