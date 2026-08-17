/**
 * @file modem_socket_config.h
 * @brief Shared AT socket data-format validation
 */

#ifndef LISA_MODEM_DRIVERS_COMMON_MODEM_SOCKET_CONFIG_H
#define LISA_MODEM_DRIVERS_COMMON_MODEM_SOCKET_CONFIG_H

#include <stdbool.h>
#include <stddef.h>

#include "at_client.h"

typedef struct {
    const char *query_cmd;
    const char *set_cmd;
    const char *expected_fragment;
} modem_socket_config_item_t;

bool modem_socket_ensure_config(at_client_t *client, const char *driver_name,
                                const modem_socket_config_item_t *items, size_t item_count);

#endif
