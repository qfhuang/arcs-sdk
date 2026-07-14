#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "lisa_ble_client.h"
#include "lisa_ble_client_stack_abi.h"

typedef struct {
    uint8_t *data;
    uint16_t length;
} fake_buffer_t;

static const lisa_stack_gatt_cli_cb_t *stack_callbacks;
static uint8_t stack_user_lid;
static uint16_t register_status;
static unsigned int unregister_calls;
static unsigned int discover_calls;
static uint8_t last_discover_type;
static uint8_t last_conidx;
static uint16_t last_handle;
static uint16_t last_length;
static uint8_t last_write[16];
static unsigned int event_register_calls;
static unsigned int event_unregister_calls;
static unsigned int event_confirm_calls;
static uint16_t last_token;

static unsigned int service_calls;
static lisa_ble_gatt_service_t last_service;
static lisa_ble_gatt_attribute_t last_attributes[4];
static unsigned int discover_complete_calls;
static unsigned int read_complete_calls;
static unsigned int write_complete_calls;
static unsigned int notification_calls;
static uint8_t last_value[16];

uint16_t gatt_user_cli_register(uint16_t preferred_mtu, uint8_t priority,
                                const lisa_stack_gatt_cli_cb_t *callbacks,
                                uint8_t *user_lid)
{
    assert(preferred_mtu >= 23);
    assert(priority == 0);
    stack_callbacks = callbacks;
    *user_lid = 4;
    stack_user_lid = *user_lid;
    return register_status;
}

uint16_t ble_gatt_user_unregister(uint8_t user_lid)
{
    assert(user_lid == stack_user_lid);
    unregister_calls++;
    return 0;
}

uint16_t ble_gatt_cli_discover_svc(uint8_t conidx, uint8_t user_lid,
                                   uint16_t dummy, uint8_t disc_type,
                                   bool full, uint16_t start_handle,
                                   uint16_t end_handle, uint8_t uuid_type,
                                   const uint8_t *uuid)
{
    assert(user_lid == stack_user_lid);
    assert(dummy == 0);
    assert(full);
    assert(start_handle == 1);
    assert(end_handle == 0xffff);
    assert(uuid_type == LISA_STACK_GATT_UUID_16);
    assert(uuid == NULL);
    last_conidx = conidx;
    last_discover_type = disc_type;
    discover_calls++;
    return 0;
}

uint16_t ble_gatt_cli_read(uint8_t conidx, uint8_t user_lid, uint16_t dummy,
                           uint16_t handle, uint16_t offset, uint16_t length)
{
    assert(user_lid == stack_user_lid);
    assert(dummy == handle);
    assert(offset == 0);
    assert(length == 0);
    last_conidx = conidx;
    last_handle = handle;
    return 0;
}

uint16_t prf_gatt_write(uint8_t conidx, uint8_t user_lid, uint16_t dummy,
                        uint8_t write_type, uint16_t handle, uint16_t length,
                        const uint8_t *value)
{
    assert(user_lid == stack_user_lid);
    assert(dummy == handle);
    assert(write_type == LISA_STACK_GATT_WRITE);
    assert(length <= sizeof(last_write));
    last_conidx = conidx;
    last_handle = handle;
    last_length = length;
    memcpy(last_write, value, length);
    return 0;
}

uint16_t ble_gatt_cli_event_register(uint8_t conidx, uint8_t user_lid,
                                     uint16_t start_handle,
                                     uint16_t end_handle)
{
    assert(user_lid == stack_user_lid);
    assert(start_handle == end_handle);
    last_conidx = conidx;
    last_handle = start_handle;
    event_register_calls++;
    return 0;
}

uint16_t ble_gatt_cli_event_unregister(uint8_t conidx, uint8_t user_lid,
                                       uint16_t start_handle,
                                       uint16_t end_handle)
{
    assert(user_lid == stack_user_lid);
    assert(start_handle == end_handle);
    last_conidx = conidx;
    last_handle = start_handle;
    event_unregister_calls++;
    return 0;
}

uint16_t ble_gatt_cli_att_event_cfm(uint8_t conidx, uint8_t user_lid,
                                    uint16_t token)
{
    assert(user_lid == stack_user_lid);
    last_conidx = conidx;
    last_token = token;
    event_confirm_calls++;
    return 0;
}

uint16_t ble_co_buf_data_len(void *buffer)
{
    return ((fake_buffer_t *)buffer)->length;
}

uint8_t *ble_co_buf_data(void *buffer)
{
    return ((fake_buffer_t *)buffer)->data;
}

static void on_service(uint8_t conidx, const lisa_ble_gatt_service_t *service,
                       void *user_data)
{
    assert(conidx == 1);
    assert(user_data == (void *)0x55);
    last_service = *service;
    assert(service->attribute_count <= 4);
    memcpy(last_attributes, service->attributes,
           service->attribute_count * sizeof(last_attributes[0]));
    last_service.attributes = last_attributes;
    service_calls++;
}

static void on_discover_complete(uint8_t conidx, uint16_t status,
                                 void *user_data)
{
    assert(conidx == 1);
    assert(status == 0);
    assert(user_data == (void *)0x55);
    discover_complete_calls++;
}

static void on_read_complete(uint8_t conidx, uint16_t handle, uint16_t status,
                             const uint8_t *value, uint16_t length,
                             bool truncated, void *user_data)
{
    assert(conidx == 1);
    assert(handle == 0x0025);
    assert(status == 0);
    assert(!truncated);
    assert(user_data == (void *)0x55);
    memcpy(last_value, value, length);
    last_length = length;
    read_complete_calls++;
}

static void on_write_complete(uint8_t conidx, uint16_t handle, uint16_t status,
                              void *user_data)
{
    assert(conidx == 1);
    assert(handle == last_handle);
    assert(status == 0);
    assert(user_data == (void *)0x55);
    write_complete_calls++;
}

static void on_notification(uint8_t conidx, uint16_t handle,
                            const uint8_t *value, uint16_t length,
                            bool indication, void *user_data)
{
    assert(conidx == 1);
    assert(handle == 0x0025);
    assert(!indication);
    assert(user_data == (void *)0x55);
    memcpy(last_value, value, length);
    last_length = length;
    notification_calls++;
}

static const lisa_ble_client_callbacks_t app_callbacks = {
    .service = on_service,
    .discover_complete = on_discover_complete,
    .read_complete = on_read_complete,
    .write_complete = on_write_complete,
    .notification = on_notification,
};

static void reset_state(void)
{
    lisa_ble_client_deinit();
    stack_callbacks = NULL;
    stack_user_lid = 0;
    register_status = 0;
    unregister_calls = 0;
    discover_calls = 0;
    last_discover_type = 0xff;
    last_conidx = 0;
    last_handle = 0;
    last_length = 0;
    event_register_calls = 0;
    event_unregister_calls = 0;
    event_confirm_calls = 0;
    last_token = 0;
    service_calls = 0;
    discover_complete_calls = 0;
    read_complete_calls = 0;
    write_complete_calls = 0;
    notification_calls = 0;
    memset(last_write, 0, sizeof(last_write));
    memset(last_value, 0, sizeof(last_value));
    memset(&last_service, 0, sizeof(last_service));
    memset(last_attributes, 0, sizeof(last_attributes));
}

static void init_client(void)
{
    assert(lisa_ble_client_init(&app_callbacks, (void *)0x55) == 0);
    assert(stack_callbacks != NULL);
    assert(stack_user_lid == 4);
}

static void test_discovers_primary_then_secondary_and_translates_service(void)
{
    lisa_stack_gatt_svc_att_t attributes[3] = {0};

    reset_state();
    init_client();
    assert(lisa_ble_client_discover_all(1) == 0);
    assert(discover_calls == 1);
    assert(last_discover_type == LISA_STACK_GATT_DISCOVER_PRIMARY_ALL);

    attributes[0].att_type = LISA_STACK_GATT_ATT_PRIMARY_SERVICE;
    attributes[0].uuid_type = LISA_STACK_GATT_UUID_16;
    attributes[0].uuid[0] = 0x0f;
    attributes[0].uuid[1] = 0x18;
    attributes[1].att_type = LISA_STACK_GATT_ATT_CHARACTERISTIC;
    attributes[1].uuid_type = LISA_STACK_GATT_UUID_16;
    attributes[1].uuid[0] = 0x19;
    attributes[1].uuid[1] = 0x2a;
    attributes[1].info.characteristic.value_handle = 3;
    attributes[1].info.characteristic.properties = 0x12;
    attributes[2].att_type = LISA_STACK_GATT_ATT_DESCRIPTOR;
    attributes[2].uuid_type = LISA_STACK_GATT_UUID_16;
    attributes[2].uuid[0] = 0x02;
    attributes[2].uuid[1] = 0x29;

    stack_callbacks->service(1, stack_user_lid, 0, 1,
                             LISA_STACK_GATT_SERVICE_COMPLETE, 3, attributes);
    assert(service_calls == 1);
    assert(last_service.start_handle == 1);
    assert(last_service.end_handle == 3);
    assert(last_service.primary);
    assert(last_service.uuid.type == LISA_BLE_UUID_16);
    assert(last_service.uuid.value[0] == 0x0f);
    assert(last_service.attribute_count == 2);
    assert(last_attributes[0].kind == LISA_BLE_GATT_ATTRIBUTE_CHARACTERISTIC);
    assert(last_attributes[0].handle == 2);
    assert(last_attributes[0].value_handle == 3);
    assert(last_attributes[0].properties == 0x12);
    assert(last_attributes[1].kind == LISA_BLE_GATT_ATTRIBUTE_DESCRIPTOR);
    assert(last_attributes[1].handle == 3);

    stack_callbacks->discover_complete(1, stack_user_lid, 0, 0);
    assert(discover_calls == 2);
    assert(last_discover_type == LISA_STACK_GATT_DISCOVER_SECONDARY_ALL);
    assert(discover_complete_calls == 0);
    stack_callbacks->discover_complete(1, stack_user_lid, 0, 0x000a);
    assert(discover_complete_calls == 1);
}

static void test_read_write_and_notification_translation(void)
{
    static uint8_t read_data[] = {'O', 'K'};
    static uint8_t notify_data[] = {88};
    static const uint8_t write_data[] = {1, 2, 3};
    fake_buffer_t read_buffer = {read_data, sizeof(read_data)};
    fake_buffer_t notify_buffer = {notify_data, sizeof(notify_data)};

    reset_state();
    init_client();

    assert(lisa_ble_client_read(1, 0x0025) == 0);
    assert(last_handle == 0x0025);
    stack_callbacks->attribute_value(1, stack_user_lid, 0x0025, 0x0025, 0,
                                     &read_buffer);
    stack_callbacks->read_complete(1, stack_user_lid, 0x0025, 0);
    assert(read_complete_calls == 1);
    assert(last_length == 2);
    assert(memcmp(last_value, "OK", 2) == 0);

    assert(lisa_ble_client_write(1, 0x0030, write_data,
                                 sizeof(write_data)) == 0);
    assert(last_handle == 0x0030);
    assert(last_length == 3);
    assert(memcmp(last_write, write_data, sizeof(write_data)) == 0);
    stack_callbacks->write_complete(1, stack_user_lid, 0x0030, 0);
    assert(write_complete_calls == 1);

    assert(lisa_ble_client_subscribe(1, 0x0025, 0x0026, true) == 0);
    assert(event_register_calls == 1);
    stack_callbacks->write_complete(1, stack_user_lid, 0x0026, 0);
    stack_callbacks->attribute_event(1, stack_user_lid, 77,
                                     LISA_STACK_GATT_EVENT_NOTIFY, true,
                                     0x0025, &notify_buffer);
    assert(notification_calls == 1);
    assert(last_value[0] == 88);
    assert(event_confirm_calls == 1);
    assert(last_token == 77);
}

static void test_deinit_unregisters_stack_user(void)
{
    reset_state();
    init_client();
    assert(lisa_ble_client_deinit() == 0);
    assert(unregister_calls == 1);
}

int main(void)
{
    test_discovers_primary_then_secondary_and_translates_service();
    test_read_write_and_notification_translation();
    test_deinit_unregisters_stack_user();
    reset_state();
    puts("lisa_ble_client_stack_local: 3 tests passed");
    return 0;
}
