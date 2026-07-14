#include "bt_stack_upper.h"

#include <stddef.h>

static const bt_stack_upper_ops_t *upper_ops;

void bt_stack_upper_register(const bt_stack_upper_ops_t *ops)
{
    __atomic_store_n(&upper_ops, ops, __ATOMIC_RELEASE);
}

static const bt_stack_upper_ops_t *bt_stack_upper_get(void)
{
    return __atomic_load_n(&upper_ops, __ATOMIC_ACQUIRE);
}

void bt_stack_upper_ble_enabled(uint16_t status)
{
    const bt_stack_upper_ops_t *ops = bt_stack_upper_get();

    if (ops != NULL && ops->ble_enabled != NULL) {
        ops->ble_enabled(status);
    }
}

void bt_stack_upper_ble_connected(uint8_t conidx, uint16_t conhdl,
                                  const gap_bdaddr_t *peer_addr)
{
    const bt_stack_upper_ops_t *ops = bt_stack_upper_get();

    if (ops != NULL && ops->ble_connected != NULL) {
        ops->ble_connected(conidx, conhdl, peer_addr);
    }
}

void bt_stack_upper_ble_disconnected(uint8_t conidx, uint16_t conhdl,
                                     uint16_t reason)
{
    const bt_stack_upper_ops_t *ops = bt_stack_upper_get();

    if (ops != NULL && ops->ble_disconnected != NULL) {
        ops->ble_disconnected(conidx, conhdl, reason);
    }
}

void bt_stack_upper_ble_bond(uint8_t conidx, uint8_t info, uint8_t value)
{
    const bt_stack_upper_ops_t *ops = bt_stack_upper_get();

    if (ops != NULL && ops->ble_bond != NULL) {
        ops->ble_bond(conidx, info, value);
    }
}

bool bt_stack_upper_ble_key_request(uint8_t conidx, uint8_t key_type,
                                    uint32_t passkey)
{
    const bt_stack_upper_ops_t *ops = bt_stack_upper_get();

    return ops != NULL && ops->ble_key_request != NULL &&
           ops->ble_key_request(conidx, key_type, passkey);
}

void bt_stack_upper_classic_enabled(uint16_t status)
{
    const bt_stack_upper_ops_t *ops = bt_stack_upper_get();

    if (ops != NULL && ops->classic_enabled != NULL) {
        ops->classic_enabled(status);
    }
}

void bt_stack_upper_classic_connected(uint8_t conidx, uint16_t conhdl,
                                      const gap_bdaddr_t *peer_addr)
{
    const bt_stack_upper_ops_t *ops = bt_stack_upper_get();

    if (ops != NULL && ops->classic_connected != NULL) {
        ops->classic_connected(conidx, conhdl, peer_addr);
    }
}

void bt_stack_upper_classic_disconnected(uint8_t conidx, uint16_t conhdl,
                                         uint16_t reason)
{
    const bt_stack_upper_ops_t *ops = bt_stack_upper_get();

    if (ops != NULL && ops->classic_disconnected != NULL) {
        ops->classic_disconnected(conidx, conhdl, reason);
    }
}

void bt_stack_upper_classic_inquiry_stopped(int16_t status)
{
    const bt_stack_upper_ops_t *ops = bt_stack_upper_get();

    if (ops != NULL && ops->classic_inquiry_stopped != NULL) {
        ops->classic_inquiry_stopped(status);
    }
}

void bt_stack_upper_classic_connect_failed(uint8_t actv_id, int16_t status)
{
    const bt_stack_upper_ops_t *ops = bt_stack_upper_get();

    if (ops != NULL && ops->classic_connect_failed != NULL) {
        ops->classic_connect_failed(actv_id, status);
    }
}

void bt_stack_upper_classic_connect_activity(uint8_t actv, int16_t status)
{
    const bt_stack_upper_ops_t *ops = bt_stack_upper_get();

    if (ops != NULL && ops->classic_connect_activity != NULL) {
        ops->classic_connect_activity(actv, status);
    }
}

void bt_stack_upper_classic_link_auth_failed(uint8_t conidx, uint8_t reason)
{
    const bt_stack_upper_ops_t *ops = bt_stack_upper_get();

    if (ops != NULL && ops->classic_link_auth_failed != NULL) {
        ops->classic_link_auth_failed(conidx, reason);
    }
}

void bt_stack_upper_classic_avrcp_key(uint8_t conidx, uint8_t key_id)
{
    const bt_stack_upper_ops_t *ops = bt_stack_upper_get();

    if (ops != NULL && ops->classic_avrcp_key != NULL) {
        ops->classic_avrcp_key(conidx, key_id);
    }
}

void bt_stack_upper_classic_avrcp_event(uint8_t conidx, uint8_t c_r,
                                        uint8_t event_id,
                                        uint8_t event_value)
{
    const bt_stack_upper_ops_t *ops = bt_stack_upper_get();

    if (ops != NULL && ops->classic_avrcp_event != NULL) {
        ops->classic_avrcp_event(conidx, c_r, event_id, event_value);
    }
}

void bt_stack_upper_classic_profile(uint8_t conidx,
                                    bt_stack_upper_profile_t profile,
                                    bool connected)
{
    const bt_stack_upper_ops_t *ops = bt_stack_upper_get();

    if (ops != NULL && ops->classic_profile != NULL) {
        ops->classic_profile(conidx, profile, connected);
    }
}

void bt_stack_upper_paired_record(
    const gap_bdaddr_t *peer_addr, bt_stack_upper_transport_t transport)
{
    const bt_stack_upper_ops_t *ops = bt_stack_upper_get();

    if (ops != NULL && ops->paired_record != NULL) {
        ops->paired_record(peer_addr, transport);
    }
}
