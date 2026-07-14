#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "lisa_ble_client.h"
#include "lisa_ble_client_internal.h"

static int fake_init_result;
static int fake_discover_result;
static int fake_read_result;
static int fake_write_result;
static int fake_event_register_result;
static int fake_event_unregister_result;
static unsigned int fake_init_calls;
static unsigned int fake_deinit_calls;
static uint8_t fake_conidx;
static uint16_t fake_handle;
static uint16_t fake_event_start;
static uint16_t fake_event_end;
static uint8_t fake_write_data[LISA_BLE_CLIENT_MAX_WRITE_LEN];
static uint16_t fake_write_length;

static unsigned int scan_report_calls;
static unsigned int scan_activity_calls;
static unsigned int connection_activity_calls;
static unsigned int conn_params_calls;
static unsigned int connection_failed_calls;
static unsigned int discover_complete_calls;
static unsigned int read_complete_calls;
static unsigned int write_complete_calls;
static unsigned int notification_calls;
static uint16_t last_status;
static uint16_t last_handle;
static uint16_t last_length;
static uint8_t last_value[32];
static bool last_scan_active;
static uint8_t last_scan_id;
static uint8_t last_activity_id;

static int fake_init(void)
{
    fake_init_calls++;
    return fake_init_result;
}

static void fake_deinit(void)
{
    fake_deinit_calls++;
}

static int fake_discover_all(uint8_t conidx)
{
    fake_conidx = conidx;
    return fake_discover_result;
}

static int fake_read(uint8_t conidx, uint16_t handle)
{
    fake_conidx = conidx;
    fake_handle = handle;
    return fake_read_result;
}

static int fake_write(uint8_t conidx, uint16_t handle, uint16_t length)
{
    fake_conidx = conidx;
    fake_handle = handle;
    fake_write_length = length;
    return fake_write_result;
}

static int fake_event_register(uint8_t conidx, uint16_t start_handle,
                               uint16_t end_handle)
{
    fake_conidx = conidx;
    fake_event_start = start_handle;
    fake_event_end = end_handle;
    return fake_event_register_result;
}

static int fake_event_unregister(uint8_t conidx, uint16_t start_handle,
                                 uint16_t end_handle)
{
    fake_conidx = conidx;
    fake_event_start = start_handle;
    fake_event_end = end_handle;
    return fake_event_unregister_result;
}

static int fake_event_confirm(uint8_t conidx, uint16_t token)
{
    (void)conidx;
    (void)token;
    return 0;
}

static const lisa_ble_client_stack_ops_t fake_ops = {
    .init = fake_init,
    .deinit = fake_deinit,
    .discover_all = fake_discover_all,
    .read = fake_read,
    .write = fake_write,
    .event_register = fake_event_register,
    .event_unregister = fake_event_unregister,
    .event_confirm = fake_event_confirm,
};

const lisa_ble_client_stack_ops_t *lisa_ble_client_stack_ops_get(void)
{
    return &fake_ops;
}

static void on_scan_report(const lisa_ble_scan_report_t *report, void *user_data)
{
    assert(user_data == (void *)0x1234);
    assert(report->rssi == -42);
    scan_report_calls++;
}

static void on_scan_activity(bool active, uint8_t scan_id, uint16_t status,
                             void *user_data)
{
    assert(user_data == (void *)0x1234);
    last_scan_active = active;
    last_scan_id = scan_id;
    last_status = status;
    scan_activity_calls++;
}

static void on_connection_activity(bool active, uint8_t activity_id,
                                   uint16_t status, void *user_data)
{
    assert(user_data == (void *)0x1234);
    last_scan_active = active;
    last_activity_id = activity_id;
    last_status = status;
    connection_activity_calls++;
}

static void on_conn_params(const lisa_ble_conn_params_t *params, void *user_data)
{
    assert(user_data == (void *)0x1234);
    assert(params->interval == 24);
    conn_params_calls++;
}

static void on_connection_failed(uint16_t status, void *user_data)
{
    assert(status == 0x3e);
    assert(user_data == (void *)0x1234);
    connection_failed_calls++;
}

static void on_discover_complete(uint8_t conidx, uint16_t status, void *user_data)
{
    assert(conidx == 1);
    assert(user_data == (void *)0x1234);
    last_status = status;
    discover_complete_calls++;
}

static void on_read_complete(uint8_t conidx, uint16_t handle, uint16_t status,
                             const uint8_t *value, uint16_t length,
                             bool truncated, void *user_data)
{
    assert(conidx == 1);
    assert(handle == 0x0025);
    assert(!truncated);
    assert(user_data == (void *)0x1234);
    last_status = status;
    last_handle = handle;
    last_length = length;
    memcpy(last_value, value, length);
    read_complete_calls++;
}

static void on_write_complete(uint8_t conidx, uint16_t handle, uint16_t status,
                              void *user_data)
{
    assert(conidx == 1);
    assert(user_data == (void *)0x1234);
    last_status = status;
    last_handle = handle;
    write_complete_calls++;
}

static void on_notification(uint8_t conidx, uint16_t handle,
                            const uint8_t *value, uint16_t length,
                            bool indication, void *user_data)
{
    assert(conidx == 1);
    assert(handle == 0x0025);
    assert(!indication);
    assert(user_data == (void *)0x1234);
    last_length = length;
    memcpy(last_value, value, length);
    notification_calls++;
}

static const lisa_ble_client_callbacks_t callbacks = {
    .scan_report = on_scan_report,
    .scan_activity = on_scan_activity,
    .connection_activity = on_connection_activity,
    .conn_params = on_conn_params,
    .connection_failed = on_connection_failed,
    .discover_complete = on_discover_complete,
    .read_complete = on_read_complete,
    .write_complete = on_write_complete,
    .notification = on_notification,
};

static void reset_fakes(void)
{
    lisa_ble_client_deinit();
    fake_init_result = 0;
    fake_discover_result = 0;
    fake_read_result = 0;
    fake_write_result = 0;
    fake_event_register_result = 0;
    fake_event_unregister_result = 0;
    fake_init_calls = 0;
    fake_deinit_calls = 0;
    fake_conidx = 0;
    fake_handle = 0;
    fake_event_start = 0;
    fake_event_end = 0;
    fake_write_length = 0;
    scan_report_calls = 0;
    scan_activity_calls = 0;
    connection_activity_calls = 0;
    conn_params_calls = 0;
    connection_failed_calls = 0;
    discover_complete_calls = 0;
    read_complete_calls = 0;
    write_complete_calls = 0;
    notification_calls = 0;
    last_status = 0;
    last_handle = 0;
    last_length = 0;
    last_scan_active = false;
    last_scan_id = 0;
    last_activity_id = 0;
    memset(fake_write_data, 0, sizeof(fake_write_data));
    memset(last_value, 0, sizeof(last_value));
}

static void init_client(void)
{
    assert(lisa_ble_client_init(&callbacks, (void *)0x1234) == 0);
}

static void test_init_validation_and_stack_failure(void)
{
    reset_fakes();
    assert(lisa_ble_client_init(NULL, NULL) == -EINVAL);
    fake_init_result = -EIO;
    assert(lisa_ble_client_init(&callbacks, NULL) == -EIO);
    assert(fake_init_calls == 1);
    fake_init_result = 0;
    assert(lisa_ble_client_init(&callbacks, (void *)0x1234) == 0);
    assert(lisa_ble_client_init(&callbacks, (void *)0x1234) == -EALREADY);
}

static void test_rejects_second_gatt_procedure_while_busy(void)
{
    reset_fakes();
    init_client();
    assert(lisa_ble_client_discover_all(1) == 0);
    assert(fake_conidx == 1);
    assert(lisa_ble_client_read(1, 0x0025) == -EBUSY);
    lisa_ble_client_stack_discover_complete(1, 0);
    assert(discover_complete_calls == 1);
    assert(lisa_ble_client_read(1, 0x0025) == 0);
}

static void test_immediate_failure_does_not_leave_client_busy(void)
{
    reset_fakes();
    init_client();
    fake_discover_result = -EIO;
    assert(lisa_ble_client_discover_all(1) == -EIO);
    fake_discover_result = 0;
    assert(lisa_ble_client_read(1, 0x0025) == 0);
}

static void test_disconnect_clears_pending_procedure(void)
{
    reset_fakes();
    init_client();
    assert(lisa_ble_client_discover_all(1) == 0);
    lisa_ble_client_stack_disconnected(1);
    assert(lisa_ble_client_read(1, 0x0025) == 0);
}

static void test_subscribe_writes_little_endian_cccd(void)
{
    reset_fakes();
    init_client();
    assert(lisa_ble_client_subscribe(1, 0x0025, 0x0026, true) == 0);
    assert(fake_event_start == 0x0025);
    assert(fake_event_end == 0x0025);
    assert(fake_handle == 0x0026);
    assert(fake_write_length == 2);
    assert(lisa_ble_client_stack_write_value(fake_write_data,
                                             sizeof(fake_write_data)) == 2);
    assert(fake_write_data[0] == 0x01);
    assert(fake_write_data[1] == 0x00);
    lisa_ble_client_stack_write_complete(1, 0x0026, 0);
    assert(write_complete_calls == 1);
}

static void test_unsubscribe_writes_zero_and_unregisters_after_completion(void)
{
    reset_fakes();
    init_client();
    assert(lisa_ble_client_subscribe(1, 0x0025, 0x0026, false) == 0);
    assert(lisa_ble_client_stack_write_value(fake_write_data,
                                             sizeof(fake_write_data)) == 2);
    assert(fake_write_data[0] == 0x00);
    assert(fake_write_data[1] == 0x00);
    lisa_ble_client_stack_write_complete(1, 0x0026, 0);
    assert(fake_event_start == 0x0025);
    assert(fake_event_end == 0x0025);
    assert(write_complete_calls == 1);
}

static void test_scan_and_connection_parameter_forwarding(void)
{
    static const uint8_t adv[] = {2, 1, 6};
    lisa_ble_scan_report_t report = {
        .rssi = -42,
        .length = sizeof(adv),
        .data = adv,
    };
    lisa_ble_conn_params_t params = {
        .conidx = 1,
        .interval = 24,
        .latency = 0,
        .supervision_timeout = 500,
    };

    reset_fakes();
    lisa_ble_client_stack_scan_report(&report);
    assert(scan_report_calls == 0);
    init_client();
    lisa_ble_client_stack_scan_report(&report);
    lisa_ble_client_stack_scan_activity(true, 2, 0x0c);
    lisa_ble_client_stack_conn_params(&params);
    lisa_ble_client_stack_connection_failed(0x3e);
    assert(scan_report_calls == 1);
    assert(scan_activity_calls == 1);
    assert(last_scan_active);
    assert(last_scan_id == 2);
    assert(last_status == 0x0c);
    lisa_ble_client_stack_connection_activity(true, 3, 0);
    assert(connection_activity_calls == 1);
    assert(last_activity_id == 3);
    assert(last_status == 0);
    assert(conn_params_calls == 1);
    assert(connection_failed_calls == 1);
}

static void test_read_and_notification_forwarding(void)
{
    static const uint8_t first[] = {0x41, 0x42};
    static const uint8_t second[] = {0x43};
    static const uint8_t notify[] = {75};

    reset_fakes();
    init_client();
    assert(lisa_ble_client_read(1, 0x0025) == 0);
    lisa_ble_client_stack_read_value(1, 0x0025, 0, first, sizeof(first));
    lisa_ble_client_stack_read_value(1, 0x0025, 2, second, sizeof(second));
    lisa_ble_client_stack_read_complete(1, 0x0025, 0);
    assert(read_complete_calls == 1);
    assert(last_status == 0);
    assert(last_length == 3);
    assert(memcmp(last_value, "ABC", 3) == 0);

    lisa_ble_client_stack_notification(1, 0x0025, notify, sizeof(notify),
                                       false, 7);
    assert(notification_calls == 1);
    assert(last_value[0] == 75);
}

static void test_argument_validation(void)
{
    static const uint8_t byte = 1;

    reset_fakes();
    assert(lisa_ble_client_read(0, 1) == -EACCES);
    init_client();
    assert(lisa_ble_client_read(LISA_BLE_CLIENT_MAX_CONNECTIONS, 1) == -EINVAL);
    assert(lisa_ble_client_read(0, 0) == -EINVAL);
    assert(lisa_ble_client_write(0, 1, NULL, 1) == -EINVAL);
    assert(lisa_ble_client_write(0, 1, &byte, 0) == -EINVAL);
    assert(lisa_ble_client_write(0, 1, &byte,
                                 LISA_BLE_CLIENT_MAX_WRITE_LEN + 1) == -EMSGSIZE);
    assert(lisa_ble_client_subscribe(0, 0, 2, true) == -EINVAL);
}

int main(void)
{
    test_init_validation_and_stack_failure();
    test_rejects_second_gatt_procedure_while_busy();
    test_immediate_failure_does_not_leave_client_busy();
    test_disconnect_clears_pending_procedure();
    test_subscribe_writes_little_endian_cccd();
    test_unsubscribe_writes_zero_and_unregisters_after_completion();
    test_scan_and_connection_parameter_forwarding();
    test_read_and_notification_forwarding();
    test_argument_validation();
    reset_fakes();
    puts("lisa_ble_client: 9 tests passed");
    return 0;
}
