/**
 * @file modem_socket_config.c
 * @brief Shared AT socket data-format validation
 */

#include "drivers/common/modem_socket_config.h"

#include <stdint.h>
#include <string.h>

#define TAG "modem_socket_config"
#include "lisa_log.h"

#define MODEM_SOCKET_CONFIG_TIMEOUT_MS 1000U
#define MODEM_SOCKET_CONFIG_RESPONSE_SIZE 128U

static bool modem_socket_config_matches(at_client_t *client,
                                        const modem_socket_config_item_t *item,
                                        char *response, size_t response_size)
{
    response[0] = '\0';
    if (!at_client_exec_text_cmd(client, item->query_cmd, response, response_size,
                                 MODEM_SOCKET_CONFIG_TIMEOUT_MS)) {
        return false;
    }
    return strstr(response, item->expected_fragment) != NULL;
}

bool modem_socket_ensure_config(at_client_t *client, const char *driver_name,
                                const modem_socket_config_item_t *items, size_t item_count)
{
    char response[MODEM_SOCKET_CONFIG_RESPONSE_SIZE];

    if (client == NULL || driver_name == NULL || items == NULL || item_count == 0U) {
        return false;
    }

    for (size_t i = 0; i < item_count; ++i) {
        const modem_socket_config_item_t *item = &items[i];
        bool set_ok;

        if (item->query_cmd == NULL || item->set_cmd == NULL ||
            item->expected_fragment == NULL) {
            return false;
        }
        if (modem_socket_config_matches(client, item, response, sizeof(response))) {
            continue;
        }

        set_ok = at_client_exec_cmd(client, &(at_cmd_desc_t){
                .cmd = item->set_cmd,
                .timeout_ms = MODEM_SOCKET_CONFIG_TIMEOUT_MS,
            }, NULL);
        if (modem_socket_config_matches(client, item, response, sizeof(response))) {
            continue;
        }
        LISA_LOGE(TAG, "%s socket data configuration failed at item %u (set=%d)",
                  driver_name, (unsigned int)i, set_ok ? 1 : 0);
        return false;
    }
    return true;
}
