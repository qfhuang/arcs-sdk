/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "lisa_ble_client_internal.h"

#include <errno.h>

static int unsupported_init(void)
{
    return -ENOTSUP;
}

static void unsupported_deinit(void)
{
}

static int unsupported_handle(uint8_t conidx, uint16_t handle)
{
    (void)conidx;
    (void)handle;
    return -ENOTSUP;
}

static int unsupported_discover(uint8_t conidx)
{
    (void)conidx;
    return -ENOTSUP;
}

static int unsupported_write(uint8_t conidx, uint16_t handle, uint16_t length)
{
    (void)conidx;
    (void)handle;
    (void)length;
    return -ENOTSUP;
}

static int unsupported_range(uint8_t conidx, uint16_t start_handle,
                             uint16_t end_handle)
{
    (void)conidx;
    (void)start_handle;
    (void)end_handle;
    return -ENOTSUP;
}

static const lisa_ble_client_stack_ops_t ipc_ops = {
    .init = unsupported_init,
    .deinit = unsupported_deinit,
    .discover_all = unsupported_discover,
    .read = unsupported_handle,
    .write = unsupported_write,
    .event_register = unsupported_range,
    .event_unregister = unsupported_range,
    .event_confirm = unsupported_handle,
};

const lisa_ble_client_stack_ops_t *lisa_ble_client_stack_ops_get(void)
{
    return &ipc_ops;
}
