#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "bt_os_task.h"
#include "btos_def.h"
#include "lisa_ble_api.h"

static union {
    max_align_t alignment;
    uint8_t bytes[1024];
} storage;

static uint8_t send_result;
static uint16_t last_msg_id;

void *btos_malloc(uint32_t size)
{
    assert(size <= sizeof(storage.bytes));
    return storage.bytes;
}

uint8_t btos_send_event(btos_task_id task_id, btos_event_t *event,
                        TickType_t timeout)
{
    assert(task_id == OS_TASK_ID_BT);
    assert(timeout == BTOS_TASK_MAX_DELAY);
    last_msg_id = event->msg_body->msg_id;
    return send_result;
}

static void test_success_is_reported_as_zero(void)
{
    uint8_t value = 0x55;

    send_result = pdTRUE;
    assert(lisa_ble_scan_param(0, 5, 160, 80) == 0);
    assert(last_msg_id == BT_OS_SCAN_START_EVT);
    assert(lisa_ble_hid_send(0, 1, 1, &value) == 0);
    assert(last_msg_id == BT_OS_HID_SEND_EVT);
}

static void test_queue_failure_is_reported_as_nonzero(void)
{
    uint8_t value = 0x55;

    send_result = pdFALSE;
    assert(lisa_ble_disconnect(0, 0x13) != 0);
    assert(last_msg_id == BT_OS_DISCONNECT_EVT);
    assert(lisa_ble_voice_data_send(0, 1, 1, &value) != 0);
    assert(last_msg_id == BT_OS_VOICE_DATA_SEND_EVT);
}

int main(void)
{
    test_success_is_reported_as_zero();
    test_queue_failure_is_reported_as_nonzero();
    puts("lisa_ble_api_local: 2 tests passed");
    return 0;
}
