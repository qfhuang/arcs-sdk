#ifndef BT_STACK_UPPER_H
#define BT_STACK_UPPER_H

#include <stdbool.h>
#include <stdint.h>

#include "ble_gap.h"

typedef enum {
    BT_STACK_UPPER_PROFILE_A2DP = 0,
    BT_STACK_UPPER_PROFILE_HFP,
} bt_stack_upper_profile_t;

typedef enum {
    BT_STACK_UPPER_TRANSPORT_BLE = 1,
    BT_STACK_UPPER_TRANSPORT_CLASSIC,
} bt_stack_upper_transport_t;

typedef struct {
    void (*ble_enabled)(uint16_t status);
    void (*ble_connected)(uint8_t conidx, uint16_t conhdl,
                          const gap_bdaddr_t *peer_addr);
    void (*ble_disconnected)(uint8_t conidx, uint16_t conhdl,
                             uint16_t reason);
    void (*ble_bond)(uint8_t conidx, uint8_t info, uint8_t value);
    bool (*ble_key_request)(uint8_t conidx, uint8_t key_type,
                            uint32_t passkey);

    void (*classic_enabled)(uint16_t status);
    void (*classic_connected)(uint8_t conidx, uint16_t conhdl,
                              const gap_bdaddr_t *peer_addr);
    void (*classic_disconnected)(uint8_t conidx, uint16_t conhdl,
                                 uint16_t reason);
    void (*classic_inquiry_stopped)(int16_t status);
    void (*classic_connect_failed)(uint8_t actv_id, int16_t status);
    void (*classic_connect_activity)(uint8_t actv, int16_t status);
    void (*classic_link_auth_failed)(uint8_t conidx, uint8_t reason);
    void (*classic_avrcp_key)(uint8_t conidx, uint8_t key_id);
    void (*classic_avrcp_event)(uint8_t conidx, uint8_t c_r,
                                uint8_t event_id, uint8_t event_value);
    void (*classic_profile)(uint8_t conidx,
                            bt_stack_upper_profile_t profile,
                            bool connected);
    void (*paired_record)(const gap_bdaddr_t *peer_addr,
                          bt_stack_upper_transport_t transport);
} bt_stack_upper_ops_t;

void bt_stack_upper_register(const bt_stack_upper_ops_t *ops);

void bt_stack_upper_ble_enabled(uint16_t status);
void bt_stack_upper_ble_connected(uint8_t conidx, uint16_t conhdl,
                                  const gap_bdaddr_t *peer_addr);
void bt_stack_upper_ble_disconnected(uint8_t conidx, uint16_t conhdl,
                                     uint16_t reason);
void bt_stack_upper_ble_bond(uint8_t conidx, uint8_t info, uint8_t value);
bool bt_stack_upper_ble_key_request(uint8_t conidx, uint8_t key_type,
                                    uint32_t passkey);

void bt_stack_upper_classic_enabled(uint16_t status);
void bt_stack_upper_classic_connected(uint8_t conidx, uint16_t conhdl,
                                      const gap_bdaddr_t *peer_addr);
void bt_stack_upper_classic_disconnected(uint8_t conidx, uint16_t conhdl,
                                         uint16_t reason);
void bt_stack_upper_classic_inquiry_stopped(int16_t status);
void bt_stack_upper_classic_connect_failed(uint8_t actv_id, int16_t status);
void bt_stack_upper_classic_connect_activity(uint8_t actv, int16_t status);
void bt_stack_upper_classic_link_auth_failed(uint8_t conidx, uint8_t reason);
void bt_stack_upper_classic_avrcp_key(uint8_t conidx, uint8_t key_id);
void bt_stack_upper_classic_avrcp_event(uint8_t conidx, uint8_t c_r,
                                        uint8_t event_id,
                                        uint8_t event_value);
void bt_stack_upper_classic_profile(uint8_t conidx,
                                    bt_stack_upper_profile_t profile,
                                    bool connected);
void bt_stack_upper_paired_record(
    const gap_bdaddr_t *peer_addr, bt_stack_upper_transport_t transport);

#endif /* BT_STACK_UPPER_H */
