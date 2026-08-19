/**
 * @file lierda_nt26_netreg.h
 * @brief LIERDA_NT26 network registration and DNS helpers
 */

#ifndef LISA_MODEM_DRIVERS_LIERDA_NT26_NETREG_H
#define LISA_MODEM_DRIVERS_LIERDA_NT26_NETREG_H

#include "drivers/lierda_nt26/lierda_nt26_endpoint_internal.h"

#ifdef __cplusplus
extern "C" {
#endif

void lierda_nt26_netreg_handle_modem_urc(lierda_nt26_endpoint_ctx_t *ctx, const char *command,
                                    at_arg_value_t *arguments, size_t arg_count);
/* Synchronize state from an already active PDP context without activating it. */
network_status_t lierda_nt26_netreg_sync_active_pdp(lierda_nt26_endpoint_ctx_t *ctx);
network_status_t lierda_nt26_netreg_network_check(lierda_nt26_endpoint_ctx_t *ctx);
bool lierda_nt26_netreg_dns_resolve(lierda_nt26_endpoint_ctx_t *ctx, const char *domain, char *ip_addr, size_t size);

#ifdef __cplusplus
}
#endif

#endif
