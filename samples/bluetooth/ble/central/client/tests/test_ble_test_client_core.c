#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "ble_test_client_core.h"

static lisa_ble_scan_report_t report_for(const uint8_t address[6],
                                         uint8_t address_type, int8_t rssi,
                                         const uint8_t *data, uint8_t length)
{
    lisa_ble_scan_report_t report = {0};

    memcpy(report.addr.addr, address, 6);
    report.addr.addr_type = address_type;
    report.rssi = rssi;
    report.data = data;
    report.length = length;
    return report;
}

static lisa_ble_uuid_t uuid16(uint16_t value)
{
    lisa_ble_uuid_t uuid = {.type = LISA_BLE_UUID_16};

    uuid.value[0] = value & 0xff;
    uuid.value[1] = value >> 8;
    return uuid;
}

static void test_parses_name_rssi_and_16_bit_services(void)
{
    static const uint8_t address[6] = {1, 2, 3, 4, 5, 6};
    static const uint8_t data[] = {
        2, 0x01, 0x06,
        5, 0x09, 'B', 'u', 'd', 's',
        5, 0x03, 0x0f, 0x18, 0x0a, 0x18,
    };
    ble_test_client_core_t core;
    lisa_ble_scan_report_t report =
        report_for(address, 1, -48, data, sizeof(data));
    const ble_test_device_t *device;

    ble_test_client_core_init(&core);
    assert(ble_test_client_scan_start(&core) == 0);
    assert(ble_test_client_merge_report(&core, &report) == 0);
    assert(core.device_count == 1);
    device = ble_test_client_device(&core, 0);
    assert(device != NULL);
    assert(strcmp(device->name, "Buds") == 0);
    assert(device->name_complete);
    assert(device->rssi == -48);
    assert(device->service_count == 2);
    assert(ble_test_uuid_equal(&device->services[0], &(lisa_ble_uuid_t){
        .type = LISA_BLE_UUID_16, .value = {0x0f, 0x18}}));
}

static void test_merges_scan_response_and_prefers_complete_name(void)
{
    static const uint8_t address[6] = {6, 5, 4, 3, 2, 1};
    static const uint8_t short_name[] = {4, 0x08, 'B', 'u', 'd'};
    static const uint8_t complete_name[] = {
        9, 0x09, 'B', 'u', 'd', 's', ' ', 'P', 'r', 'o'};
    ble_test_client_core_t core;
    lisa_ble_scan_report_t first =
        report_for(address, 0, -60, short_name, sizeof(short_name));
    lisa_ble_scan_report_t second =
        report_for(address, 0, -42, complete_name, sizeof(complete_name));

    ble_test_client_core_init(&core);
    ble_test_client_scan_start(&core);
    assert(ble_test_client_merge_report(&core, &first) == 0);
    assert(ble_test_client_merge_report(&core, &second) == 0);
    assert(core.device_count == 1);
    assert(strcmp(core.devices[0].name, "Buds Pro") == 0);
    assert(core.devices[0].name_complete);
    assert(core.devices[0].rssi == -42);
}

static void test_keeps_valid_fields_before_malformed_tail(void)
{
    static const uint8_t address[6] = {1, 1, 1, 1, 1, 1};
    static const uint8_t data[] = {
        3, 0x09, 'O', 'K',
        8, 0x03, 0x0f,
    };
    ble_test_client_core_t core;
    lisa_ble_scan_report_t report =
        report_for(address, 0, -50, data, sizeof(data));

    ble_test_client_core_init(&core);
    ble_test_client_scan_start(&core);
    assert(ble_test_client_merge_report(&core, &report) == 0);
    assert(strcmp(core.devices[0].name, "OK") == 0);
    assert(core.devices[0].malformed_data);
    assert(core.devices[0].service_count == 0);
}

static void test_extracts_128_bit_uuid_and_deduplicates_reports(void)
{
    static const uint8_t address[6] = {9, 8, 7, 6, 5, 4};
    static const uint8_t data[] = {
        17, 0x07,
        0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
        0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff,
    };
    ble_test_client_core_t core;
    lisa_ble_scan_report_t report =
        report_for(address, 1, -55, data, sizeof(data));

    ble_test_client_core_init(&core);
    ble_test_client_scan_start(&core);
    assert(ble_test_client_merge_report(&core, &report) == 0);
    assert(ble_test_client_merge_report(&core, &report) == 0);
    assert(core.devices[0].service_count == 1);
    assert(core.devices[0].services[0].type == LISA_BLE_UUID_128);
    assert(core.devices[0].services[0].value[15] == 0xff);
}

static void test_compares_advertised_and_discovered_services(void)
{
    static const uint8_t address[6] = {2, 2, 2, 2, 2, 2};
    static const uint8_t data[] = {3, 0x03, 0x0f, 0x18};
    ble_test_client_core_t core;
    lisa_ble_scan_report_t report =
        report_for(address, 0, -40, data, sizeof(data));
    lisa_ble_uuid_t battery = uuid16(0x180f);
    lisa_ble_uuid_t device_info = uuid16(0x180a);

    ble_test_client_core_init(&core);
    ble_test_client_scan_start(&core);
    ble_test_client_merge_report(&core, &report);
    ble_test_client_scan_stop(&core);
    assert(ble_test_client_connect_start(&core, 0, 1000) == 0);
    ble_test_client_connected(&core, 1, 2200);
    ble_test_client_discovery_reset(&core);
    assert(ble_test_client_discovery_add(&core, &battery) == 0);
    assert(ble_test_client_service_advertised(&core, &battery));
    assert(ble_test_client_service_discovered(&core, &battery));
    assert(!ble_test_client_service_advertised(&core, &device_info));
    assert(!ble_test_client_service_discovered(&core, &device_info));
}

static void test_state_machine_and_connection_timing(void)
{
    static const uint8_t address[6] = {3, 3, 3, 3, 3, 3};
    ble_test_client_core_t core;
    lisa_ble_scan_report_t report = report_for(address, 0, -40, NULL, 0);

    ble_test_client_core_init(&core);
    assert(core.state == BLE_TEST_STATE_READY);
    assert(ble_test_client_connect_start(&core, 0, 0) == -ENOENT);
    assert(ble_test_client_scan_start(&core) == 0);
    assert(ble_test_client_scan_start(&core) == -EBUSY);
    assert(ble_test_client_merge_report(&core, &report) == 0);
    assert(ble_test_client_scan_stop(&core) == 0);
    assert(ble_test_client_connect_start(&core, 0, 1000) == 0);
    assert(core.state == BLE_TEST_STATE_CONNECTING);
    ble_test_client_connected(&core, 2, 2500);
    assert(core.state == BLE_TEST_STATE_CONNECTED);
    assert(core.connect_elapsed_ms == 1500);
    assert(ble_test_client_gatt_start(&core) == 0);
    assert(ble_test_client_gatt_start(&core) == -EBUSY);
    ble_test_client_gatt_complete(&core);
    assert(core.state == BLE_TEST_STATE_CONNECTED);
    ble_test_client_disconnected(&core, 0x13, 3000);
    assert(core.state == BLE_TEST_STATE_READY);
    assert(core.last_disconnect_reason == 0x13);
    core.state = BLE_TEST_STATE_CONNECTING;
    ble_test_client_connect_failed(&core, 0x3e);
    assert(core.state == BLE_TEST_STATE_READY);
    assert(core.last_connect_status == 0x3e);
}

static void test_finds_scanned_device_by_display_address(void)
{
    static const uint8_t address[6] = {0x26, 0x48, 0x6b,
                                       0xc9, 0x4e, 0x57};
    ble_test_client_core_t core;
    lisa_ble_scan_report_t report = report_for(address, 1, -40, NULL, 0);

    ble_test_client_core_init(&core);
    assert(ble_test_client_scan_start(&core) == 0);
    assert(ble_test_client_merge_report(&core, &report) == 0);
    assert(ble_test_client_find_device_by_address(
               &core, "57:4E:C9:6B:48:26") == 0);
    assert(ble_test_client_find_device_by_address(
               &core, "57:4e:c9:6b:48:26") == 0);
    assert(ble_test_client_find_device_by_address(
               &core, "57:4E:C9:6B:48:27") == -ENOENT);
    assert(ble_test_client_find_device_by_address(
               &core, "57-4E-C9-6B-48-26") == -EINVAL);
    assert(ble_test_client_find_device_by_address(
               &core, "57:4E:C9:6B:48:2G") == -EINVAL);
}

static void test_monitor_requires_full_duration_and_fails_on_disconnect(void)
{
    ble_test_client_core_t core;

    ble_test_client_core_init(&core);
    core.state = BLE_TEST_STATE_CONNECTED;
    assert(ble_test_client_monitor_start(&core, 1000, 300) == 0);
    assert(ble_test_client_monitor_poll(&core, 300999) ==
           BLE_TEST_MONITOR_RUNNING);
    assert(ble_test_client_monitor_poll(&core, 301000) ==
           BLE_TEST_MONITOR_PASSED);

    core.state = BLE_TEST_STATE_CONNECTED;
    assert(ble_test_client_monitor_start(&core, 500000, 300) == 0);
    ble_test_client_disconnected(&core, 0x08, 501000);
    assert(ble_test_client_monitor_poll(&core, 501000) ==
           BLE_TEST_MONITOR_FAILED);
}

int main(void)
{
    test_parses_name_rssi_and_16_bit_services();
    test_merges_scan_response_and_prefers_complete_name();
    test_keeps_valid_fields_before_malformed_tail();
    test_extracts_128_bit_uuid_and_deduplicates_reports();
    test_compares_advertised_and_discovered_services();
    test_state_machine_and_connection_timing();
    test_finds_scanned_device_by_display_address();
    test_monitor_requires_full_duration_and_fails_on_disconnect();
    puts("ble_test_client_core: 8 tests passed");
    return 0;
}
