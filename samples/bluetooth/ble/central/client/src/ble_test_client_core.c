/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "ble_test_client_core.h"

#include <errno.h>
#include <limits.h>
#include <stddef.h>
#include <string.h>

#define AD_TYPE_SHORT_NAME 0x08U
#define AD_TYPE_COMPLETE_NAME 0x09U
#define AD_TYPE_UUID16_INCOMPLETE 0x02U
#define AD_TYPE_UUID16_COMPLETE 0x03U
#define AD_TYPE_UUID32_INCOMPLETE 0x04U
#define AD_TYPE_UUID32_COMPLETE 0x05U
#define AD_TYPE_UUID128_INCOMPLETE 0x06U
#define AD_TYPE_UUID128_COMPLETE 0x07U

static bool same_address(const lisa_ble_addr_t *left,
                         const lisa_ble_addr_t *right)
{
    return left->addr_type == right->addr_type &&
           memcmp(left->addr, right->addr, sizeof(left->addr)) == 0;
}

bool ble_test_uuid_equal(const lisa_ble_uuid_t *left,
                         const lisa_ble_uuid_t *right)
{
    if (left == NULL || right == NULL || left->type != right->type ||
        (left->type != LISA_BLE_UUID_16 && left->type != LISA_BLE_UUID_32 &&
         left->type != LISA_BLE_UUID_128)) {
        return false;
    }
    return memcmp(left->value, right->value, left->type) == 0;
}

static bool uuid_in_list(const lisa_ble_uuid_t *list, uint8_t count,
                         const lisa_ble_uuid_t *uuid)
{
    uint8_t index;

    for (index = 0; index < count; ++index) {
        if (ble_test_uuid_equal(&list[index], uuid)) {
            return true;
        }
    }
    return false;
}

static void add_advertised_uuid(ble_test_device_t *device,
                                const lisa_ble_uuid_t *uuid)
{
    if (uuid_in_list(device->services, device->service_count, uuid)) {
        return;
    }
    if (device->service_count >= BLE_TEST_MAX_ADVERTISED_SERVICES) {
        device->services_truncated = true;
        return;
    }
    device->services[device->service_count++] = *uuid;
}

static void parse_name(ble_test_device_t *device, uint8_t type,
                       const uint8_t *value, uint8_t length)
{
    uint8_t copy_length;
    bool complete = type == AD_TYPE_COMPLETE_NAME;

    if (length == 0 || (!complete && device->name_complete)) {
        return;
    }
    copy_length = length;
    if (copy_length > BLE_TEST_MAX_NAME_LENGTH) {
        copy_length = BLE_TEST_MAX_NAME_LENGTH;
        device->name_truncated = true;
    }
    memcpy(device->name, value, copy_length);
    device->name[copy_length] = '\0';
    device->name_complete = complete;
}

static uint8_t uuid_size_for_ad_type(uint8_t type)
{
    switch (type) {
    case AD_TYPE_UUID16_INCOMPLETE:
    case AD_TYPE_UUID16_COMPLETE:
        return LISA_BLE_UUID_16;
    case AD_TYPE_UUID32_INCOMPLETE:
    case AD_TYPE_UUID32_COMPLETE:
        return LISA_BLE_UUID_32;
    case AD_TYPE_UUID128_INCOMPLETE:
    case AD_TYPE_UUID128_COMPLETE:
        return LISA_BLE_UUID_128;
    default:
        return 0;
    }
}

static void parse_services(ble_test_device_t *device, uint8_t uuid_size,
                           const uint8_t *value, uint8_t length)
{
    uint8_t offset;

    if ((length % uuid_size) != 0) {
        device->malformed_data = true;
    }
    for (offset = 0; (uint16_t)offset + uuid_size <= length;
         offset = (uint8_t)(offset + uuid_size)) {
        lisa_ble_uuid_t uuid = {.type = uuid_size};

        memcpy(uuid.value, value + offset, uuid_size);
        add_advertised_uuid(device, &uuid);
    }
}

static void parse_advertising_data(ble_test_device_t *device,
                                   const uint8_t *data, uint8_t length)
{
    uint16_t offset = 0;

    if (length == 0) {
        return;
    }
    if (data == NULL) {
        device->malformed_data = true;
        return;
    }

    while (offset < length) {
        uint8_t field_length = data[offset];
        uint8_t type;
        const uint8_t *value;
        uint8_t value_length;
        uint8_t uuid_size;

        if (field_length == 0) {
            break;
        }
        if (field_length < 1 || offset + field_length + 1U > length) {
            device->malformed_data = true;
            break;
        }

        type = data[offset + 1U];
        value = data + offset + 2U;
        value_length = field_length - 1U;
        if (type == AD_TYPE_SHORT_NAME || type == AD_TYPE_COMPLETE_NAME) {
            parse_name(device, type, value, value_length);
        } else {
            uuid_size = uuid_size_for_ad_type(type);
            if (uuid_size != 0) {
                parse_services(device, uuid_size, value, value_length);
            }
        }
        offset += field_length + 1U;
    }
}

void ble_test_client_core_init(ble_test_client_core_t *core)
{
    if (core == NULL) {
        return;
    }
    memset(core, 0, sizeof(*core));
    core->state = BLE_TEST_STATE_READY;
    core->selected_index = UINT8_MAX;
}

int ble_test_client_scan_start(ble_test_client_core_t *core)
{
    if (core == NULL) {
        return -EINVAL;
    }
    if (core->state != BLE_TEST_STATE_READY) {
        return -EBUSY;
    }
    memset(core->devices, 0, sizeof(core->devices));
    core->device_count = 0;
    core->selected_index = UINT8_MAX;
    core->state = BLE_TEST_STATE_SCANNING;
    return 0;
}

int ble_test_client_scan_stop(ble_test_client_core_t *core)
{
    if (core == NULL) {
        return -EINVAL;
    }
    if (core->state != BLE_TEST_STATE_SCANNING) {
        return -EACCES;
    }
    core->state = BLE_TEST_STATE_READY;
    return 0;
}

int ble_test_client_merge_report(ble_test_client_core_t *core,
                                 const lisa_ble_scan_report_t *report)
{
    ble_test_device_t *device = NULL;
    uint8_t index;

    if (core == NULL || report == NULL) {
        return -EINVAL;
    }
    if (core->state != BLE_TEST_STATE_SCANNING) {
        return -EACCES;
    }

    for (index = 0; index < core->device_count; ++index) {
        if (same_address(&core->devices[index].addr, &report->addr)) {
            device = &core->devices[index];
            break;
        }
    }
    if (device == NULL) {
        if (core->device_count >= BLE_TEST_MAX_DEVICES) {
            return -ENOSPC;
        }
        index = core->device_count++;
        device = &core->devices[index];
        memset(device, 0, sizeof(*device));
        device->addr = report->addr;
    }

    device->rssi = report->rssi;
    parse_advertising_data(device, report->data, report->length);
    return index;
}

const ble_test_device_t *ble_test_client_device(
    const ble_test_client_core_t *core, uint8_t index)
{
    if (core == NULL || index >= core->device_count) {
        return NULL;
    }
    return &core->devices[index];
}

static int hex_nibble(char value)
{
    if (value >= '0' && value <= '9') {
        return value - '0';
    }
    if (value >= 'a' && value <= 'f') {
        return value - 'a' + 10;
    }
    if (value >= 'A' && value <= 'F') {
        return value - 'A' + 10;
    }
    return -1;
}

int ble_test_client_find_device_by_address(
    const ble_test_client_core_t *core, const char *address)
{
    uint8_t parsed[6];
    uint8_t index;

    if (core == NULL || address == NULL || strlen(address) != 17U) {
        return -EINVAL;
    }
    for (index = 0; index < 6U; ++index) {
        size_t offset = (size_t)index * 3U;
        int high = hex_nibble(address[offset]);
        int low = hex_nibble(address[offset + 1U]);

        if (high < 0 || low < 0 ||
            (index < 5U && address[offset + 2U] != ':')) {
            return -EINVAL;
        }
        parsed[5U - index] = (uint8_t)((high << 4) | low);
    }

    for (index = 0; index < core->device_count; ++index) {
        if (memcmp(core->devices[index].addr.addr, parsed,
                   sizeof(parsed)) == 0) {
            return index;
        }
    }
    return -ENOENT;
}

int ble_test_client_connect_start(ble_test_client_core_t *core, uint8_t index,
                                  uint32_t now_ms)
{
    if (core == NULL) {
        return -EINVAL;
    }
    if (core->state != BLE_TEST_STATE_READY) {
        return -EBUSY;
    }
    if (index >= core->device_count) {
        return -ENOENT;
    }
    core->selected_index = index;
    core->connect_started_ms = now_ms;
    core->state = BLE_TEST_STATE_CONNECTING;
    return 0;
}

void ble_test_client_connected(ble_test_client_core_t *core, uint8_t conidx,
                               uint32_t now_ms)
{
    if (core == NULL || core->state != BLE_TEST_STATE_CONNECTING) {
        return;
    }
    core->conidx = conidx;
    core->connect_elapsed_ms = now_ms - core->connect_started_ms;
    core->connected_at_ms = now_ms;
    core->last_connect_status = 0;
    core->last_disconnect_reason = 0;
    core->state = BLE_TEST_STATE_CONNECTED;
}

void ble_test_client_connect_failed(ble_test_client_core_t *core,
                                    uint16_t status)
{
    if (core == NULL || core->state != BLE_TEST_STATE_CONNECTING) {
        return;
    }
    core->last_connect_status = status;
    core->state = BLE_TEST_STATE_READY;
}

void ble_test_client_disconnected(ble_test_client_core_t *core,
                                  uint16_t reason, uint32_t now_ms)
{
    (void)now_ms;
    if (core == NULL) {
        return;
    }
    if (core->monitor_result == BLE_TEST_MONITOR_RUNNING) {
        core->monitor_result = BLE_TEST_MONITOR_FAILED;
    }
    core->last_disconnect_reason = reason;
    core->state = BLE_TEST_STATE_READY;
}

int ble_test_client_gatt_start(ble_test_client_core_t *core)
{
    if (core == NULL) {
        return -EINVAL;
    }
    if (core->state != BLE_TEST_STATE_CONNECTED) {
        return core->state == BLE_TEST_STATE_GATT_BUSY ? -EBUSY : -EACCES;
    }
    core->state = BLE_TEST_STATE_GATT_BUSY;
    return 0;
}

void ble_test_client_gatt_complete(ble_test_client_core_t *core)
{
    if (core != NULL && core->state == BLE_TEST_STATE_GATT_BUSY) {
        core->state = BLE_TEST_STATE_CONNECTED;
    }
}

void ble_test_client_discovery_reset(ble_test_client_core_t *core)
{
    if (core == NULL) {
        return;
    }
    core->discovered_service_count = 0;
    core->discovered_services_truncated = false;
    memset(core->discovered_services, 0, sizeof(core->discovered_services));
}

int ble_test_client_discovery_add(ble_test_client_core_t *core,
                                  const lisa_ble_uuid_t *uuid)
{
    if (core == NULL || uuid == NULL) {
        return -EINVAL;
    }
    if (uuid_in_list(core->discovered_services,
                     core->discovered_service_count, uuid)) {
        return 0;
    }
    if (core->discovered_service_count >= BLE_TEST_MAX_DISCOVERED_SERVICES) {
        core->discovered_services_truncated = true;
        return -ENOSPC;
    }
    core->discovered_services[core->discovered_service_count++] = *uuid;
    return 0;
}

bool ble_test_client_service_advertised(const ble_test_client_core_t *core,
                                        const lisa_ble_uuid_t *uuid)
{
    const ble_test_device_t *device;

    if (core == NULL || uuid == NULL ||
        core->selected_index >= core->device_count) {
        return false;
    }
    device = &core->devices[core->selected_index];
    return uuid_in_list(device->services, device->service_count, uuid);
}

bool ble_test_client_service_discovered(const ble_test_client_core_t *core,
                                        const lisa_ble_uuid_t *uuid)
{
    return core != NULL && uuid != NULL &&
           uuid_in_list(core->discovered_services,
                        core->discovered_service_count, uuid);
}

int ble_test_client_monitor_start(ble_test_client_core_t *core,
                                  uint32_t now_ms, uint32_t duration_seconds)
{
    if (core == NULL || duration_seconds == 0 ||
        duration_seconds > UINT32_MAX / 1000U) {
        return -EINVAL;
    }
    if (core->state != BLE_TEST_STATE_CONNECTED) {
        return -EACCES;
    }
    core->monitor_started_ms = now_ms;
    core->monitor_duration_ms = duration_seconds * 1000U;
    core->monitor_result = BLE_TEST_MONITOR_RUNNING;
    return 0;
}

ble_test_monitor_result_t ble_test_client_monitor_poll(
    ble_test_client_core_t *core, uint32_t now_ms)
{
    if (core == NULL) {
        return BLE_TEST_MONITOR_IDLE;
    }
    if (core->monitor_result == BLE_TEST_MONITOR_RUNNING &&
        now_ms - core->monitor_started_ms >= core->monitor_duration_ms) {
        core->monitor_result = BLE_TEST_MONITOR_PASSED;
    }
    return core->monitor_result;
}
