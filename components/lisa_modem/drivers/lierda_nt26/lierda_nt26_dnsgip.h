/**
 * @file lierda_nt26_dnsgip.h
 * @brief LIERDA_NT26 DNS URC helpers
 */

#ifndef LISA_MODEM_DRIVERS_LIERDA_NT26_DNSGIP_H
#define LISA_MODEM_DRIVERS_LIERDA_NT26_DNSGIP_H

#include "at_client.h"

#ifdef __cplusplus
extern "C" {
#endif

bool lierda_nt26_dnsgip_try_extract_ip(at_arg_value_t *args, size_t count,
                                  char *ip_addr, size_t size, bool *done);

#ifdef __cplusplus
}
#endif

#endif
