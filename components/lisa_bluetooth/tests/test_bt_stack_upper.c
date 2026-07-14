#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "bt_stack_upper.h"

static unsigned int classic_enabled_calls;
static unsigned int ble_connected_calls;
static unsigned int profile_calls;
static unsigned int key_request_calls;
static unsigned int paired_record_calls;
static uint16_t last_status;
static uint8_t last_conidx;
static uint16_t last_conhdl;
static gap_bdaddr_t last_addr;
static bt_stack_upper_profile_t last_profile;
static bool last_connected;
static bt_stack_upper_transport_t last_transport;

static void on_classic_enabled(uint16_t status)
{
    classic_enabled_calls++;
    last_status = status;
}

static void on_ble_connected(uint8_t conidx, uint16_t conhdl,
                             const gap_bdaddr_t *peer_addr)
{
    ble_connected_calls++;
    last_conidx = conidx;
    last_conhdl = conhdl;
    last_addr = *peer_addr;
}

static bool on_ble_key_request(uint8_t conidx, uint8_t key_type,
                               uint32_t passkey)
{
    assert(conidx == 2);
    assert(key_type == 3);
    assert(passkey == 123456);
    key_request_calls++;
    return true;
}

static void on_classic_profile(uint8_t conidx,
                               bt_stack_upper_profile_t profile,
                               bool connected)
{
    profile_calls++;
    last_conidx = conidx;
    last_profile = profile;
    last_connected = connected;
}

static void on_paired_record(const gap_bdaddr_t *peer_addr,
                             bt_stack_upper_transport_t transport)
{
    paired_record_calls++;
    last_addr = *peer_addr;
    last_transport = transport;
}

static const bt_stack_upper_ops_t fake_ops = {
    .classic_enabled = on_classic_enabled,
    .ble_connected = on_ble_connected,
    .ble_key_request = on_ble_key_request,
    .classic_profile = on_classic_profile,
    .paired_record = on_paired_record,
};

static void test_unregistered_callbacks_are_safe(void)
{
    gap_bdaddr_t addr = {0};

    bt_stack_upper_register(NULL);
    bt_stack_upper_classic_enabled(1);
    bt_stack_upper_ble_connected(0, 1, &addr);
    bt_stack_upper_classic_profile(0, BT_STACK_UPPER_PROFILE_A2DP, true);

    assert(!bt_stack_upper_ble_key_request(0, 0, 0));
    assert(classic_enabled_calls == 0);
    assert(ble_connected_calls == 0);
    assert(profile_calls == 0);
}

static void test_registered_callbacks_receive_typed_events(void)
{
    gap_bdaddr_t addr = {
        .addr = {1, 2, 3, 4, 5, 6},
        .addr_type = 1,
    };

    bt_stack_upper_register(&fake_ops);
    bt_stack_upper_classic_enabled(0x1234);
    bt_stack_upper_ble_connected(2, 0x0042, &addr);
    bt_stack_upper_classic_profile(2, BT_STACK_UPPER_PROFILE_HFP, true);
    bt_stack_upper_paired_record(
        &addr, BT_STACK_UPPER_TRANSPORT_CLASSIC);

    assert(bt_stack_upper_ble_key_request(2, 3, 123456));
    assert(classic_enabled_calls == 1);
    assert(last_status == 0x1234);
    assert(ble_connected_calls == 1);
    assert(last_conidx == 2);
    assert(last_conhdl == 0x0042);
    assert(last_addr.addr_type == 1);
    assert(last_addr.addr[5] == 6);
    assert(profile_calls == 1);
    assert(last_profile == BT_STACK_UPPER_PROFILE_HFP);
    assert(last_connected);
    assert(key_request_calls == 1);
    assert(paired_record_calls == 1);
    assert(last_transport == BT_STACK_UPPER_TRANSPORT_CLASSIC);
}

int main(void)
{
    test_unregistered_callbacks_are_safe();
    test_registered_callbacks_receive_typed_events();
    puts("bt_stack_upper: 2 tests passed");
    return 0;
}
