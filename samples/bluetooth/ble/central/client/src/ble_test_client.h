/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef BLE_TEST_CLIENT_H
#define BLE_TEST_CLIENT_H

#include <stdint.h>

int ble_test_client_app_init(void);
void ble_test_client_on_stack_ready(uint16_t status);
int ble_test_client_shell_command(int argc, char **argv);

#endif /* BLE_TEST_CLIENT_H */
