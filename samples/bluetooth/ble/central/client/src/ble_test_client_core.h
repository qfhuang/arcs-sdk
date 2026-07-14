/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef BLE_TEST_CLIENT_CORE_H
#define BLE_TEST_CLIENT_CORE_H

#include <stdbool.h>
#include <stdint.h>

#include "lisa_ble_client.h"

#define BLE_TEST_MAX_DEVICES 32U
#define BLE_TEST_MAX_NAME_LENGTH 63U
#define BLE_TEST_MAX_ADVERTISED_SERVICES 16U
#define BLE_TEST_MAX_DISCOVERED_SERVICES 32U

typedef enum {
    BLE_TEST_STATE_READY = 0,
    BLE_TEST_STATE_SCANNING,
    BLE_TEST_STATE_CONNECTING,
    BLE_TEST_STATE_CONNECTED,
    BLE_TEST_STATE_GATT_BUSY,
} ble_test_state_t;

typedef enum {
    BLE_TEST_MONITOR_IDLE = 0,
    BLE_TEST_MONITOR_RUNNING,
    BLE_TEST_MONITOR_PASSED,
    BLE_TEST_MONITOR_FAILED,
} ble_test_monitor_result_t;

typedef struct {
    lisa_ble_addr_t addr;
    int8_t rssi;
    char name[BLE_TEST_MAX_NAME_LENGTH + 1U];
    bool name_complete;
    bool name_truncated;
    bool malformed_data;
    bool services_truncated;
    uint8_t service_count;
    lisa_ble_uuid_t services[BLE_TEST_MAX_ADVERTISED_SERVICES];
} ble_test_device_t;

typedef struct {
    ble_test_state_t state;
    uint8_t device_count;
    ble_test_device_t devices[BLE_TEST_MAX_DEVICES];
    uint8_t selected_index;
    uint8_t conidx;
    uint32_t connect_started_ms;
    uint32_t connected_at_ms;
    uint32_t connect_elapsed_ms;
    uint16_t last_connect_status;
    uint16_t last_disconnect_reason;
    uint8_t discovered_service_count;
    bool discovered_services_truncated;
    lisa_ble_uuid_t discovered_services[BLE_TEST_MAX_DISCOVERED_SERVICES];
    ble_test_monitor_result_t monitor_result;
    uint32_t monitor_started_ms;
    uint32_t monitor_duration_ms;
} ble_test_client_core_t;

void ble_test_client_core_init(ble_test_client_core_t *core);
int ble_test_client_scan_start(ble_test_client_core_t *core);
int ble_test_client_scan_stop(ble_test_client_core_t *core);
int ble_test_client_merge_report(ble_test_client_core_t *core,
                                 const lisa_ble_scan_report_t *report);
const ble_test_device_t *ble_test_client_device(
    const ble_test_client_core_t *core, uint8_t index);
int ble_test_client_find_device_by_address(
    const ble_test_client_core_t *core, const char *address);
bool ble_test_uuid_equal(const lisa_ble_uuid_t *left,
                         const lisa_ble_uuid_t *right);
int ble_test_client_connect_start(ble_test_client_core_t *core, uint8_t index,
                                  uint32_t now_ms);
void ble_test_client_connected(ble_test_client_core_t *core, uint8_t conidx,
                               uint32_t now_ms);
void ble_test_client_connect_failed(ble_test_client_core_t *core,
                                    uint16_t status);
void ble_test_client_disconnected(ble_test_client_core_t *core,
                                  uint16_t reason, uint32_t now_ms);
int ble_test_client_gatt_start(ble_test_client_core_t *core);
void ble_test_client_gatt_complete(ble_test_client_core_t *core);
void ble_test_client_discovery_reset(ble_test_client_core_t *core);
int ble_test_client_discovery_add(ble_test_client_core_t *core,
                                  const lisa_ble_uuid_t *uuid);
bool ble_test_client_service_advertised(const ble_test_client_core_t *core,
                                        const lisa_ble_uuid_t *uuid);
bool ble_test_client_service_discovered(const ble_test_client_core_t *core,
                                        const lisa_ble_uuid_t *uuid);
int ble_test_client_monitor_start(ble_test_client_core_t *core,
                                  uint32_t now_ms, uint32_t duration_seconds);
ble_test_monitor_result_t ble_test_client_monitor_poll(
    ble_test_client_core_t *core, uint32_t now_ms);

#endif /* BLE_TEST_CLIENT_CORE_H */
