/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "ble_central"
#include <lisa_log.h>

#include "ble_test_client.h"
#include "ble_test_client_core.h"

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "FreeRTOS.h"
#include "queue.h"
#include "semphr.h"
#include "task.h"
#include "lisa_ble_api.h"
#include "lisa_ble_client.h"
#include "lisa_bluetooth.h"
#include "shell.h"

#define BLE_EVENT_QUEUE_LENGTH 8U
#define BLE_EVENT_MAX_ATTRIBUTES 40U
#define BLE_SCAN_DEFAULT_SECONDS 10U
#define BLE_MONITOR_DEFAULT_SECONDS 300U
#define BLE_SCAN_MAX_SECONDS 3600U
#define BLE_MONITOR_MAX_SECONDS 86400U
#define BLE_SCAN_ID 0U
#define BLE_SCAN_TYPE_OBSERVER 2U
#define BLE_SCAN_PROPERTIES_1M_ACTIVE 0x05U
#define BLE_CONNECTION_PHY_1M 1U
#define BLE_SCAN_INTERVAL 160U
#define BLE_SCAN_WINDOW 80U
#define BLE_CONN_INTERVAL_MIN 24U
#define BLE_CONN_INTERVAL_MAX 40U
#define BLE_CONN_LATENCY 0U
#define BLE_CONN_SUPERVISION_TIMEOUT 500U
#define BLE_DISCONNECT_REMOTE_USER 0x13U

typedef enum {
    APP_EVENT_STACK_READY = 0,
    APP_EVENT_SCAN_REPORT,
    APP_EVENT_SCAN_ACTIVITY,
    APP_EVENT_CONNECT_ACTIVITY,
    APP_EVENT_CONNECTED,
    APP_EVENT_CONNECT_FAILED,
    APP_EVENT_DISCONNECTED,
    APP_EVENT_CONN_PARAMS,
    APP_EVENT_SERVICE,
    APP_EVENT_DISCOVER_COMPLETE,
    APP_EVENT_READ_COMPLETE,
    APP_EVENT_WRITE_COMPLETE,
    APP_EVENT_NOTIFICATION,
} app_event_type_t;

typedef struct {
    lisa_ble_gatt_service_t service;
    lisa_ble_gatt_attribute_t attributes[BLE_EVENT_MAX_ATTRIBUTES];
} app_service_event_t;

typedef struct {
    uint8_t conidx;
    uint16_t handle;
    uint16_t status;
    uint16_t length;
    bool truncated;
    uint8_t value[LISA_BLE_CLIENT_MAX_READ_LEN];
} app_value_event_t;

typedef struct {
    app_event_type_t type;
    union {
        int ready_status;
        struct {
            lisa_ble_scan_report_t report;
            uint8_t data[UINT8_MAX];
        } scan;
        struct {
            bool active;
            uint8_t scan_id;
            uint16_t status;
        } scan_activity;
        struct {
            bool active;
            uint8_t activity_id;
            uint16_t status;
        } connect_activity;
        struct {
            uint8_t conidx;
            uint16_t conhdl;
            lisa_ble_addr_t peer;
        } connected;
        uint16_t connect_status;
        struct {
            uint8_t conidx;
            uint16_t conhdl;
            uint16_t reason;
        } disconnected;
        lisa_ble_conn_params_t conn_params;
        app_service_event_t service;
        struct {
            uint8_t conidx;
            uint16_t status;
        } procedure;
        app_value_event_t value;
        struct {
            uint8_t conidx;
            uint16_t handle;
            uint16_t status;
        } write;
        struct {
            uint8_t conidx;
            uint16_t handle;
            uint16_t length;
            bool indication;
            uint8_t value[LISA_BLE_CLIENT_MAX_READ_LEN];
        } notification;
    } data;
} app_event_t;

typedef struct {
    ble_test_client_core_t core;
    QueueHandle_t queue;
    SemaphoreHandle_t lock;
    bool stack_ready;
    bool conn_params_valid;
    lisa_ble_conn_params_t conn_params;
    uint32_t scan_deadline_ms;
    uint32_t scan_report_count;
    uint32_t notification_count;
    bool monitor_reported;
} ble_test_client_app_t;

static ble_test_client_app_t app;

static uint32_t now_ms(void)
{
    return (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
}

static bool deadline_reached(uint32_t now, uint32_t deadline)
{
    return (int32_t)(now - deadline) >= 0;
}

static void lock_app(void)
{
    xSemaphoreTake(app.lock, portMAX_DELAY);
}

static void unlock_app(void)
{
    xSemaphoreGive(app.lock);
}

static void post_event(const app_event_t *event)
{
    if (app.queue == NULL || xQueueSend(app.queue, event, 0) != pdPASS) {
        LOGW("event queue full, type=%u", (unsigned int)event->type);
    }
}

static void on_scan_report(const lisa_ble_scan_report_t *report, void *user_data)
{
    app_event_t event = {.type = APP_EVENT_SCAN_REPORT};

    (void)user_data;
    event.data.scan.report = *report;
    if (report->length > 0 && report->data != NULL) {
        memcpy(event.data.scan.data, report->data, report->length);
        event.data.scan.report.data = event.data.scan.data;
    } else {
        event.data.scan.report.data = NULL;
    }
    post_event(&event);
}

static void on_scan_activity(bool active, uint8_t scan_id, uint16_t status,
                             void *user_data)
{
    app_event_t event = {.type = APP_EVENT_SCAN_ACTIVITY};

    (void)user_data;
    event.data.scan_activity.active = active;
    event.data.scan_activity.scan_id = scan_id;
    event.data.scan_activity.status = status;
    post_event(&event);
}

static void on_connection_activity(bool active, uint8_t activity_id,
                                   uint16_t status, void *user_data)
{
    app_event_t event = {.type = APP_EVENT_CONNECT_ACTIVITY};

    (void)user_data;
    event.data.connect_activity.active = active;
    event.data.connect_activity.activity_id = activity_id;
    event.data.connect_activity.status = status;
    post_event(&event);
}

static void on_conn_params(const lisa_ble_conn_params_t *params,
                           void *user_data)
{
    app_event_t event = {.type = APP_EVENT_CONN_PARAMS};

    (void)user_data;
    event.data.conn_params = *params;
    post_event(&event);
}

static void on_connection_failed(uint16_t status, void *user_data)
{
    app_event_t event = {.type = APP_EVENT_CONNECT_FAILED};

    (void)user_data;
    event.data.connect_status = status;
    post_event(&event);
}

static void on_service(uint8_t conidx,
                       const lisa_ble_gatt_service_t *service,
                       void *user_data)
{
    app_event_t event = {.type = APP_EVENT_SERVICE};
    uint8_t count;

    (void)user_data;
    (void)conidx;
    event.data.service.service = *service;
    count = service->attribute_count;
    if (count > BLE_EVENT_MAX_ATTRIBUTES) {
        count = BLE_EVENT_MAX_ATTRIBUTES;
        event.data.service.service.truncated = true;
    }
    event.data.service.service.attribute_count = count;
    if (count > 0 && service->attributes != NULL) {
        memcpy(event.data.service.attributes, service->attributes,
               count * sizeof(event.data.service.attributes[0]));
    }
    event.data.service.service.attributes = event.data.service.attributes;
    post_event(&event);
}

static void on_discover_complete(uint8_t conidx, uint16_t status,
                                 void *user_data)
{
    app_event_t event = {.type = APP_EVENT_DISCOVER_COMPLETE};

    (void)user_data;
    event.data.procedure.conidx = conidx;
    event.data.procedure.status = status;
    post_event(&event);
}

static void on_read_complete(uint8_t conidx, uint16_t handle, uint16_t status,
                             const uint8_t *value, uint16_t length,
                             bool truncated, void *user_data)
{
    app_event_t event = {.type = APP_EVENT_READ_COMPLETE};

    (void)user_data;
    event.data.value.conidx = conidx;
    event.data.value.handle = handle;
    event.data.value.status = status;
    event.data.value.truncated = truncated;
    event.data.value.length = length;
    if (event.data.value.length > sizeof(event.data.value.value)) {
        event.data.value.length = sizeof(event.data.value.value);
        event.data.value.truncated = true;
    }
    if (event.data.value.length > 0 && value != NULL) {
        memcpy(event.data.value.value, value, event.data.value.length);
    }
    post_event(&event);
}

static void on_write_complete(uint8_t conidx, uint16_t handle,
                              uint16_t status, void *user_data)
{
    app_event_t event = {.type = APP_EVENT_WRITE_COMPLETE};

    (void)user_data;
    event.data.write.conidx = conidx;
    event.data.write.handle = handle;
    event.data.write.status = status;
    post_event(&event);
}

static void on_notification(uint8_t conidx, uint16_t handle,
                            const uint8_t *value, uint16_t length,
                            bool indication, void *user_data)
{
    app_event_t event = {.type = APP_EVENT_NOTIFICATION};

    (void)user_data;
    event.data.notification.conidx = conidx;
    event.data.notification.handle = handle;
    event.data.notification.indication = indication;
    event.data.notification.length = length;
    if (event.data.notification.length >
        sizeof(event.data.notification.value)) {
        event.data.notification.length =
            sizeof(event.data.notification.value);
    }
    if (event.data.notification.length > 0 && value != NULL) {
        memcpy(event.data.notification.value, value,
               event.data.notification.length);
    }
    post_event(&event);
}

static const lisa_ble_client_callbacks_t client_callbacks = {
    .scan_report = on_scan_report,
    .scan_activity = on_scan_activity,
    .connection_activity = on_connection_activity,
    .conn_params = on_conn_params,
    .connection_failed = on_connection_failed,
    .service = on_service,
    .discover_complete = on_discover_complete,
    .read_complete = on_read_complete,
    .write_complete = on_write_complete,
    .notification = on_notification,
};

static void on_connected(uint8_t conidx, uint16_t conhdl,
                         const gap_bdaddr_t *peer_addr)
{
    app_event_t event = {.type = APP_EVENT_CONNECTED};

    event.data.connected.conidx = conidx;
    event.data.connected.conhdl = conhdl;
    if (peer_addr != NULL) {
        memcpy(event.data.connected.peer.addr, peer_addr->addr,
               sizeof(event.data.connected.peer.addr));
        event.data.connected.peer.addr_type = peer_addr->addr_type;
    }
    post_event(&event);
}

static void on_disconnected(uint8_t conidx, uint16_t conhdl,
                            uint16_t reason)
{
    app_event_t event = {.type = APP_EVENT_DISCONNECTED};

    event.data.disconnected.conidx = conidx;
    event.data.disconnected.conhdl = conhdl;
    event.data.disconnected.reason = reason;
    post_event(&event);
}

static void print_uuid_log(const lisa_ble_uuid_t *uuid)
{
    int index;

    if (uuid->type == LISA_BLE_UUID_16) {
        LOGI("uuid=0x%02X%02X", uuid->value[1], uuid->value[0]);
        return;
    }
    if (uuid->type == LISA_BLE_UUID_32) {
        LOGI("uuid=0x%02X%02X%02X%02X", uuid->value[3], uuid->value[2],
             uuid->value[1], uuid->value[0]);
        return;
    }
    printf("[I][%s] uuid=", LOG_TAG);
    for (index = 15; index >= 0; --index) {
        printf("%02X", uuid->value[index]);
    }
    printf("\n");
}

static void print_bytes_log(const uint8_t *value, uint16_t length)
{
    uint16_t index;

    printf("[I][%s] data[%u]=", LOG_TAG, length);
    for (index = 0; index < length; ++index) {
        printf("%02X", value[index]);
        if (index + 1U < length) {
            printf(" ");
        }
    }
    printf(" ascii=\"");
    for (index = 0; index < length; ++index) {
        putchar(value[index] >= 32 && value[index] <= 126 ? value[index] : '.');
    }
    printf("\"\n");
}

static void report_service_summary_locked(uint16_t status)
{
    lisa_ble_uuid_t battery = {.type = LISA_BLE_UUID_16,
                               .value = {0x0f, 0x18}};
    lisa_ble_uuid_t device_info = {.type = LISA_BLE_UUID_16,
                                   .value = {0x0a, 0x18}};
    const ble_test_device_t *device;
    uint8_t index;

    LOGI("service discovery complete status=0x%04X", status);
    LOGI("Battery Service 0x180F: %s",
         ble_test_client_service_discovered(&app.core, &battery)
             ? "present"
             : "missing");
    LOGI("Device Information 0x180A: %s",
         ble_test_client_service_discovered(&app.core, &device_info)
             ? "present"
             : "missing");

    device = ble_test_client_device(&app.core, app.core.selected_index);
    if (device == NULL) {
        return;
    }
    for (index = 0; index < device->service_count; ++index) {
        if (!ble_test_client_service_discovered(&app.core,
                                                &device->services[index])) {
            LOGW("advertised service missing from GATT database");
            print_uuid_log(&device->services[index]);
        }
    }
}

static void process_event(const app_event_t *event)
{
    uint8_t index;
    uint32_t current = now_ms();

    lock_app();
    switch (event->type) {
    case APP_EVENT_STACK_READY:
        app.stack_ready = event->data.ready_status == 0;
        if (app.stack_ready) {
            LOGI("BLE central client ready");
        } else {
            LOGE("BLE central client init failed: %d",
                 event->data.ready_status);
        }
        break;
    case APP_EVENT_SCAN_REPORT:
    {
        lisa_ble_scan_report_t report = event->data.scan.report;
        int merge_result;

        report.data = report.length > 0 ? event->data.scan.data : NULL;
        merge_result = ble_test_client_merge_report(&app.core, &report);
        if (merge_result >= 0) {
            app.scan_report_count++;
            if (app.scan_report_count == 1U) {
                LOGI("first scan report received");
            }
        }
        break;
    }
    case APP_EVENT_SCAN_ACTIVITY:
        LOGI("scan activity active=%u id=%u status=0x%04X",
             event->data.scan_activity.active,
             event->data.scan_activity.scan_id,
             event->data.scan_activity.status);
        if (event->data.scan_activity.active &&
            event->data.scan_activity.status != 0 &&
            app.core.state == BLE_TEST_STATE_SCANNING) {
            ble_test_client_scan_stop(&app.core);
            app.scan_deadline_ms = 0;
            LOGE("scan activity failed");
        }
        break;
    case APP_EVENT_CONNECT_ACTIVITY:
        LOGI("connection activity active=%u id=%u status=0x%04X",
             event->data.connect_activity.active,
             event->data.connect_activity.activity_id,
             event->data.connect_activity.status);
        break;
    case APP_EVENT_CONNECTED:
        ble_test_client_connected(&app.core, event->data.connected.conidx,
                                  current);
        app.conn_params_valid = false;
        app.notification_count = 0;
        LOGI("connected conidx=%u handle=0x%04X elapsed=%lu ms",
             event->data.connected.conidx, event->data.connected.conhdl,
             (unsigned long)app.core.connect_elapsed_ms);
        break;
    case APP_EVENT_CONNECT_FAILED:
        ble_test_client_connect_failed(&app.core,
                                       event->data.connect_status);
        LOGE("connection failed status=0x%04X", event->data.connect_status);
        break;
    case APP_EVENT_DISCONNECTED:
        ble_test_client_disconnected(&app.core,
                                     event->data.disconnected.reason, current);
        app.conn_params_valid = false;
        LOGW("disconnected reason=0x%04X",
             event->data.disconnected.reason);
        if (app.core.monitor_result == BLE_TEST_MONITOR_FAILED &&
            !app.monitor_reported) {
            LOGE("stability monitor FAIL");
            app.monitor_reported = true;
        }
        break;
    case APP_EVENT_CONN_PARAMS:
        app.conn_params = event->data.conn_params;
        app.conn_params_valid = true;
        LOGI("connection params interval=%u (%u.%02u ms), latency=%u, timeout=%u (%u ms)",
             app.conn_params.interval,
             (app.conn_params.interval * 125U) / 100U,
             (app.conn_params.interval * 125U) % 100U,
             app.conn_params.latency, app.conn_params.supervision_timeout,
             app.conn_params.supervision_timeout * 10U);
        break;
    case APP_EVENT_SERVICE:
        ble_test_client_discovery_add(&app.core,
                                      &event->data.service.service.uuid);
        LOGI("service handles=0x%04X-0x%04X primary=%u attrs=%u%s",
             event->data.service.service.start_handle,
             event->data.service.service.end_handle,
             event->data.service.service.primary,
             event->data.service.service.attribute_count,
             event->data.service.service.truncated ? " truncated" : "");
        print_uuid_log(&event->data.service.service.uuid);
        for (index = 0;
             index < event->data.service.service.attribute_count; ++index) {
            const lisa_ble_gatt_attribute_t *attribute =
                &event->data.service.attributes[index];
            LOGI("  attr kind=%u handle=0x%04X value=0x%04X props=0x%02X",
                 attribute->kind, attribute->handle,
                 attribute->value_handle, attribute->properties);
            print_uuid_log(&attribute->uuid);
        }
        break;
    case APP_EVENT_DISCOVER_COMPLETE:
        ble_test_client_gatt_complete(&app.core);
        report_service_summary_locked(event->data.procedure.status);
        break;
    case APP_EVENT_READ_COMPLETE:
        ble_test_client_gatt_complete(&app.core);
        LOGI("read handle=0x%04X status=0x%04X length=%u%s",
             event->data.value.handle, event->data.value.status,
             event->data.value.length,
             event->data.value.truncated ? " truncated" : "");
        print_bytes_log(event->data.value.value,
                        event->data.value.length);
        break;
    case APP_EVENT_WRITE_COMPLETE:
        ble_test_client_gatt_complete(&app.core);
        LOGI("write handle=0x%04X status=0x%04X",
             event->data.write.handle, event->data.write.status);
        break;
    case APP_EVENT_NOTIFICATION:
        app.notification_count++;
        LOGI("%s handle=0x%04X count=%lu length=%u",
             event->data.notification.indication ? "indication" : "notify",
             event->data.notification.handle,
             (unsigned long)app.notification_count,
             event->data.notification.length);
        print_bytes_log(event->data.notification.value,
                        event->data.notification.length);
        break;
    default:
        break;
    }
    unlock_app();
}

static void poll_timeouts(void)
{
    bool stop_scan = false;
    bool monitor_passed = false;
    uint32_t current = now_ms();
    uint32_t scan_report_count = 0;
    uint8_t device_count = 0;

    lock_app();
    if (app.scan_deadline_ms != 0 &&
        app.core.state == BLE_TEST_STATE_SCANNING &&
        deadline_reached(current, app.scan_deadline_ms)) {
        ble_test_client_scan_stop(&app.core);
        app.scan_deadline_ms = 0;
        scan_report_count = app.scan_report_count;
        device_count = app.core.device_count;
        stop_scan = true;
    }
    if (ble_test_client_monitor_poll(&app.core, current) ==
            BLE_TEST_MONITOR_PASSED &&
        !app.monitor_reported) {
        app.monitor_reported = true;
        monitor_passed = true;
    }
    unlock_app();

    if (stop_scan) {
        lisa_ble_scan_stop(BLE_SCAN_ID);
        LOGI("scan complete reports=%lu devices=%u",
             (unsigned long)scan_report_count, device_count);
    }
    if (monitor_passed) {
        LOGI("stability monitor PASS");
    }
}

static void event_task(void *argument)
{
    app_event_t event;

    (void)argument;
    while (1) {
        if (xQueueReceive(app.queue, &event, pdMS_TO_TICKS(100)) == pdPASS) {
            process_event(&event);
        }
        poll_timeouts();
    }
}

int ble_test_client_app_init(void)
{
    memset(&app, 0, sizeof(app));
    ble_test_client_core_init(&app.core);
    app.lock = xSemaphoreCreateMutex();
    app.queue = xQueueCreate(BLE_EVENT_QUEUE_LENGTH, sizeof(app_event_t));
    if (app.lock == NULL || app.queue == NULL) {
        return -ENOMEM;
    }
    if (xTaskCreate(event_task, "ble_test", 2048, NULL, 5, NULL) != pdPASS) {
        return -ENOMEM;
    }
    lisa_ble_register_conn_cb(on_connected);
    lisa_ble_register_disc_cb(on_disconnected);
    return 0;
}

void ble_test_client_on_stack_ready(uint16_t status)
{
    app_event_t event = {.type = APP_EVENT_STACK_READY};

    if (status == 0) {
        event.data.ready_status =
            lisa_ble_client_init(&client_callbacks, NULL);
    } else {
        event.data.ready_status = -(int)status;
    }
    post_event(&event);
}

static const char *state_name(ble_test_state_t state)
{
    static const char *const names[] = {
        "READY", "SCANNING", "CONNECTING", "CONNECTED", "GATT_BUSY"};

    return state < (sizeof(names) / sizeof(names[0])) ? names[state]
                                                      : "UNKNOWN";
}

static bool parse_number(const char *text, uint32_t maximum, uint32_t *value)
{
    char *end;
    unsigned long parsed;

    if (text == NULL || value == NULL || text[0] == '\0' || text[0] == '-') {
        return false;
    }
    parsed = strtoul(text, &end, 0);
    if (*end != '\0' || parsed > maximum) {
        return false;
    }
    *value = (uint32_t)parsed;
    return true;
}

static void print_uuid_shell(Shell *shell, const lisa_ble_uuid_t *uuid)
{
    int index;

    if (uuid->type == LISA_BLE_UUID_16) {
        shellPrint(shell, "0x%02X%02X", uuid->value[1], uuid->value[0]);
        return;
    }
    if (uuid->type == LISA_BLE_UUID_32) {
        shellPrint(shell, "0x%02X%02X%02X%02X", uuid->value[3],
                   uuid->value[2], uuid->value[1], uuid->value[0]);
        return;
    }
    for (index = 15; index >= 0; --index) {
        shellPrint(shell, "%02X", uuid->value[index]);
    }
}

static void print_help(Shell *shell)
{
    shellPrint(shell,
               "ble scan [seconds]\n"
               "ble list\n"
               "ble connect <index|address>\n"
               "ble services\n"
               "ble read <handle>\n"
               "ble notify <value_handle> <cccd_handle> on|off\n"
               "ble status\n"
               "ble monitor [seconds]\n"
               "ble disconnect\n");
}

static int command_scan(Shell *shell, int argc, char **argv)
{
    uint32_t seconds = BLE_SCAN_DEFAULT_SECONDS;
    int ret;

    if (argc > 1 || (argc == 1 &&
        (!parse_number(argv[0], BLE_SCAN_MAX_SECONDS, &seconds) || seconds == 0))) {
        shellPrint(shell, "usage: ble scan [1-%u]\n", BLE_SCAN_MAX_SECONDS);
        return -EINVAL;
    }
    lock_app();
    if (!app.stack_ready) {
        unlock_app();
        shellPrint(shell, "BLE stack not ready\n");
        return -EAGAIN;
    }
    ret = ble_test_client_scan_start(&app.core);
    if (ret == 0) {
        app.scan_deadline_ms = now_ms() + seconds * 1000U;
        app.scan_report_count = 0;
    }
    unlock_app();
    if (ret != 0) {
        shellPrint(shell, "scan rejected: %d\n", ret);
        return ret;
    }

    ret = lisa_ble_scan_param(BLE_SCAN_TYPE_OBSERVER,
                              BLE_SCAN_PROPERTIES_1M_ACTIVE,
                              BLE_SCAN_INTERVAL, BLE_SCAN_WINDOW);
    if (ret != 0) {
        lock_app();
        ble_test_client_scan_stop(&app.core);
        app.scan_deadline_ms = 0;
        unlock_app();
        shellPrint(shell, "scan start failed: %d\n", ret);
        return -EIO;
    }
    shellPrint(shell, "active scan started for %lu seconds\n",
               (unsigned long)seconds);
    return 0;
}

static int command_list(Shell *shell)
{
    uint8_t index;
    uint8_t service_index;

    lock_app();
    shellPrint(shell, "devices: %u\n", app.core.device_count);
    for (index = 0; index < app.core.device_count; ++index) {
        const ble_test_device_t *device = &app.core.devices[index];
        shellPrint(shell,
                   "[%u] %s addr=%02X:%02X:%02X:%02X:%02X:%02X type=%u RSSI=%d dBm",
                   index, device->name[0] != '\0' ? device->name : "<unknown>",
                   device->addr.addr[5], device->addr.addr[4],
                   device->addr.addr[3], device->addr.addr[2],
                   device->addr.addr[1], device->addr.addr[0],
                   device->addr.addr_type, device->rssi);
        if (device->malformed_data) {
            shellPrint(shell, " malformed-ad");
        }
        shellPrint(shell, "\n  services:");
        for (service_index = 0; service_index < device->service_count;
             ++service_index) {
            shellPrint(shell, " ");
            print_uuid_shell(shell, &device->services[service_index]);
        }
        if (device->services_truncated) {
            shellPrint(shell, " ...");
        }
        shellPrint(shell, "\n");
    }
    unlock_app();
    return 0;
}

static int command_connect(Shell *shell, int argc, char **argv)
{
    lisa_ble_addr_t address;
    uint32_t numeric_index;
    int index;
    int ret;

    if (argc != 1) {
        shellPrint(shell, "usage: ble connect <index|address>\n");
        return -EINVAL;
    }
    lock_app();
    if (parse_number(argv[0], UINT8_MAX, &numeric_index)) {
        index = (int)numeric_index;
    } else {
        index = ble_test_client_find_device_by_address(&app.core, argv[0]);
    }
    if (index < 0) {
        unlock_app();
        if (index == -ENOENT) {
            shellPrint(shell, "device not found in scan cache\n");
        } else {
            shellPrint(shell, "usage: ble connect <index|address>\n");
        }
        return index;
    }
    ret = ble_test_client_connect_start(&app.core, (uint8_t)index, now_ms());
    if (ret == 0) {
        address = app.core.devices[index].addr;
    }
    unlock_app();
    if (ret != 0) {
        shellPrint(shell, "connect rejected: %d\n", ret);
        return ret;
    }

    ret = lisa_ble_connect(&address, BLE_CONNECTION_PHY_1M,
                           BLE_CONN_INTERVAL_MIN,
                           BLE_CONN_INTERVAL_MAX, BLE_CONN_LATENCY,
                           BLE_CONN_SUPERVISION_TIMEOUT);
    if (ret != 0) {
        lock_app();
        ble_test_client_connect_failed(&app.core, ret);
        unlock_app();
        shellPrint(shell, "connect start failed: %d\n", ret);
        return -EIO;
    }
    shellPrint(shell, "connecting to %s (index %d)\n", argv[0], index);
    return 0;
}

static int command_services(Shell *shell)
{
    uint8_t conidx;
    int ret;

    lock_app();
    ret = ble_test_client_gatt_start(&app.core);
    if (ret == 0) {
        conidx = app.core.conidx;
        ble_test_client_discovery_reset(&app.core);
    }
    unlock_app();
    if (ret == 0) {
        ret = lisa_ble_client_discover_all(conidx);
        if (ret != 0) {
            lock_app();
            ble_test_client_gatt_complete(&app.core);
            unlock_app();
        }
    }
    if (ret == 0) {
        shellPrint(shell, "service discovery started\n");
    } else {
        shellPrint(shell, "service discovery failed: %d\n", ret);
    }
    return ret;
}

static int command_read(Shell *shell, int argc, char **argv)
{
    uint32_t handle;
    uint8_t conidx;
    int ret;

    if (argc != 1 || !parse_number(argv[0], UINT16_MAX, &handle) ||
        handle == 0) {
        shellPrint(shell, "usage: ble read <handle>\n");
        return -EINVAL;
    }
    lock_app();
    ret = ble_test_client_gatt_start(&app.core);
    conidx = app.core.conidx;
    unlock_app();
    if (ret == 0) {
        ret = lisa_ble_client_read(conidx, (uint16_t)handle);
        if (ret != 0) {
            lock_app();
            ble_test_client_gatt_complete(&app.core);
            unlock_app();
        }
    }
    if (ret == 0) {
        shellPrint(shell, "read started\n");
    } else {
        shellPrint(shell, "read failed: %d\n", ret);
    }
    return ret;
}

static int command_notify(Shell *shell, int argc, char **argv)
{
    uint32_t value_handle;
    uint32_t cccd_handle;
    uint8_t conidx;
    bool enable;
    int ret;

    if (argc != 3 || !parse_number(argv[0], UINT16_MAX, &value_handle) ||
        !parse_number(argv[1], UINT16_MAX, &cccd_handle) ||
        value_handle == 0 || cccd_handle == 0 ||
        (strcmp(argv[2], "on") != 0 && strcmp(argv[2], "off") != 0)) {
        shellPrint(shell,
                   "usage: ble notify <value_handle> <cccd_handle> on|off\n");
        return -EINVAL;
    }
    enable = strcmp(argv[2], "on") == 0;
    lock_app();
    ret = ble_test_client_gatt_start(&app.core);
    conidx = app.core.conidx;
    unlock_app();
    if (ret == 0) {
        ret = lisa_ble_client_subscribe(conidx, (uint16_t)value_handle,
                                        (uint16_t)cccd_handle, enable);
        if (ret != 0) {
            lock_app();
            ble_test_client_gatt_complete(&app.core);
            unlock_app();
        }
    }
    if (ret == 0) {
        shellPrint(shell, "notification update started\n");
    } else {
        shellPrint(shell, "notification update failed: %d\n", ret);
    }
    return ret;
}

static int command_status(Shell *shell)
{
    uint32_t connected_ms = 0;

    lock_app();
    if (app.core.state == BLE_TEST_STATE_CONNECTED ||
        app.core.state == BLE_TEST_STATE_GATT_BUSY) {
        connected_ms = now_ms() - app.core.connected_at_ms;
    }
    shellPrint(shell,
               "state=%s stack_ready=%u opened=%u conidx=%u connect_time=%lu ms connected=%lu ms notifications=%lu\n",
               state_name(app.core.state), app.stack_ready,
               lisa_bluetooth_is_opened(), app.core.conidx,
               (unsigned long)app.core.connect_elapsed_ms,
               (unsigned long)connected_ms,
               (unsigned long)app.notification_count);
    if (app.conn_params_valid) {
        shellPrint(shell,
                   "interval=%u (%u.%02u ms) latency=%u timeout=%u (%u ms)\n",
                   app.conn_params.interval,
                   (app.conn_params.interval * 125U) / 100U,
                   (app.conn_params.interval * 125U) % 100U,
                   app.conn_params.latency,
                   app.conn_params.supervision_timeout,
                   app.conn_params.supervision_timeout * 10U);
    }
    shellPrint(shell,
               "last_connect_status=0x%04X last_disconnect_reason=0x%04X monitor=%u\n",
               app.core.last_connect_status,
               app.core.last_disconnect_reason, app.core.monitor_result);
    unlock_app();
    return 0;
}

static int command_monitor(Shell *shell, int argc, char **argv)
{
    uint32_t seconds = BLE_MONITOR_DEFAULT_SECONDS;
    int ret;

    if (argc > 1 || (argc == 1 &&
        (!parse_number(argv[0], BLE_MONITOR_MAX_SECONDS, &seconds) || seconds == 0))) {
        shellPrint(shell, "usage: ble monitor [1-%u]\n",
                   BLE_MONITOR_MAX_SECONDS);
        return -EINVAL;
    }
    lock_app();
    ret = ble_test_client_monitor_start(&app.core, now_ms(), seconds);
    if (ret == 0) {
        app.monitor_reported = false;
    }
    unlock_app();
    if (ret == 0) {
        shellPrint(shell, "monitor started for %lu seconds\n",
                   (unsigned long)seconds);
    } else {
        shellPrint(shell, "monitor failed: %d\n", ret);
    }
    return ret;
}

static int command_disconnect(Shell *shell)
{
    uint8_t conidx;
    int ret;

    lock_app();
    if (app.core.state != BLE_TEST_STATE_CONNECTED &&
        app.core.state != BLE_TEST_STATE_GATT_BUSY) {
        unlock_app();
        shellPrint(shell, "not connected\n");
        return -EACCES;
    }
    conidx = app.core.conidx;
    unlock_app();
    ret = lisa_ble_disconnect(conidx, BLE_DISCONNECT_REMOTE_USER);
    if (ret == 0) {
        shellPrint(shell, "disconnect requested\n");
    } else {
        shellPrint(shell, "disconnect failed: %d\n", ret);
    }
    return ret == 0 ? 0 : -EIO;
}

int ble_test_client_shell_command(int argc, char **argv)
{
    Shell *shell = shellGetCurrent();
    const char *command;

    if (argc < 2) {
        print_help(shell);
        return 0;
    }
    command = argv[1];
    if (strcmp(command, "scan") == 0) {
        return command_scan(shell, argc - 2, argv + 2);
    }
    if (strcmp(command, "list") == 0) {
        return argc == 2 ? command_list(shell) : -EINVAL;
    }
    if (strcmp(command, "connect") == 0) {
        return command_connect(shell, argc - 2, argv + 2);
    }
    if (strcmp(command, "services") == 0) {
        return argc == 2 ? command_services(shell) : -EINVAL;
    }
    if (strcmp(command, "read") == 0) {
        return command_read(shell, argc - 2, argv + 2);
    }
    if (strcmp(command, "notify") == 0) {
        return command_notify(shell, argc - 2, argv + 2);
    }
    if (strcmp(command, "status") == 0) {
        return argc == 2 ? command_status(shell) : -EINVAL;
    }
    if (strcmp(command, "monitor") == 0) {
        return command_monitor(shell, argc - 2, argv + 2);
    }
    if (strcmp(command, "disconnect") == 0) {
        return argc == 2 ? command_disconnect(shell) : -EINVAL;
    }
    print_help(shell);
    return -EINVAL;
}
