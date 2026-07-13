/**
 * @file lierda_nt26_at_cmd.h
 * @brief LIERDA_NT26 AT transaction helpers
 */

#ifndef LISA_MODEM_DRIVERS_LIERDA_NT26_AT_CMD_H
#define LISA_MODEM_DRIVERS_LIERDA_NT26_AT_CMD_H

#include "lierda_nt26_endpoint.h"

#ifdef __cplusplus
extern "C" {
#endif

void lierda_nt26_at_cmd_handle_urc(lierda_nt26_endpoint_ctx_t *ctx, const char *command,
                              at_arg_value_t *arguments, size_t arg_count);
bool lierda_nt26_at_cmd_connect(lierda_nt26_endpoint_t *endpoint, const char *host, uint16_t port);
bool lierda_nt26_at_cmd_open_udp_service(lierda_nt26_endpoint_t *endpoint);
int lierda_nt26_at_cmd_disconnect(lierda_nt26_endpoint_t *endpoint);
int lierda_nt26_at_cmd_send_chunk(lierda_nt26_endpoint_t *endpoint, const void *data, size_t length,
                             const char *host, uint16_t port);
int lierda_nt26_at_cmd_send(lierda_nt26_endpoint_t *endpoint, const void *data, size_t length,
                       const char *host, uint16_t port);
int lierda_nt26_at_cmd_prefetch(lierda_nt26_endpoint_t *endpoint);

#ifdef __cplusplus
}
#endif

#endif
