#ifndef __MRPC_BT_S2M_API_MSG_H__
#define __MRPC_BT_S2M_API_MSG_H__
#include <stddef.h>    // standard definitions
#include <stdint.h>    // standard integer definition
#include <stdbool.h>   // boolean definition
#include "ls_err.h"
#include "ls_bt_type.h"
#include "mrpc.h"
#include "btos_def.h"
#include "bt_ipc_api.h"

#define MRPC_BT_S2M_NETCFG_SSID_MAX_LEN 36
#define MRPC_BT_S2M_NETCFG_PWD_MAX_LEN  64

typedef struct
{
    struct mrpc_req_msg hdr;
    uint32_t size;
} mrpc_cp_btos_malloc_api_req_t;

typedef struct
{
    struct mrpc_resp_msg hdr;
    void * buffer_ptr;
} mrpc_cp_btos_malloc_api_resp_t;

typedef struct
{
    struct mrpc_req_msg hdr;
    void * ptr;
} mrpc_cp_btos_free_api_req_t;

typedef struct
{
    struct mrpc_resp_msg hdr;
} mrpc_cp_btos_free_api_resp_t;

typedef struct
{
    struct mrpc_req_msg hdr;
    char ssid[MRPC_BT_S2M_NETCFG_SSID_MAX_LEN];
    char pwd[MRPC_BT_S2M_NETCFG_PWD_MAX_LEN];
} mrpc_netcfg_wifi_connect_ipc_req_t;

typedef struct
{
    struct mrpc_resp_msg hdr;
} mrpc_netcfg_wifi_connect_ipc_resp_t;

#endif //__MRPC_BT_S2M_API_MSG_H__
