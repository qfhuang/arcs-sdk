#ifndef __MRPC_BT_S2M_API_CLIENT_H__
#define __MRPC_BT_S2M_API_CLIENT_H__

#include <stdint.h>
#include "ls_err.h"

ls_err_t cp_btos_malloc_api(void ** buffer_ptr, uint32_t size);

ls_err_t cp_btos_free_api(void ** ptr);

int32_t netcfg_wifi_connect_ipc(const char *ssid, const char *pwd);

#endif
