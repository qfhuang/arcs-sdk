#ifndef __MRPC_UTILS_S2M_API_MSG_H__
#define __MRPC_UTILS_S2M_API_MSG_H__
#include <stdint.h>
#include "ls_err.h"
#include "mrpc.h"
#include "pm.h"

typedef struct
{
    struct mrpc_req_msg hdr;
} mrpc_ls_read_temp_voltage_req_t;

typedef struct
{
    struct mrpc_resp_msg hdr;
    float vout;
} mrpc_ls_read_temp_voltage_resp_t;

typedef struct
{
    struct mrpc_req_msg hdr;
} mrpc_ls_get_mac_from_nvs_req_t;

typedef struct
{
    struct mrpc_resp_msg hdr;
    uint8_t mac_addr[6];
} mrpc_ls_get_mac_from_nvs_resp_t;

typedef struct
{
    struct mrpc_req_msg hdr;
} mrpc_ls_get_mac_customized_req_t;

typedef struct
{
    struct mrpc_resp_msg hdr;
    uint8_t mac_addr[6];
} mrpc_ls_get_mac_customized_resp_t;

#if CONFIG_PM
typedef struct
{
    struct mrpc_req_msg hdr;
    pm_config_t config;
} mrpc_pm_s2m_sync_config_req_t;

typedef struct
{
    struct mrpc_resp_msg hdr;
} mrpc_pm_s2m_sync_config_resp_t;

#ifdef CONFIG_PM_CALENDAR
typedef struct
{
    struct mrpc_req_msg hdr;
} mrpc_pm_s2m_disable_rtc_wakeup_req_t;

typedef struct
{
    struct mrpc_resp_msg hdr;
} mrpc_pm_s2m_disable_rtc_wakeup_resp_t;

typedef struct
{
    struct mrpc_req_msg hdr;
    uint32_t time_in_s;
} mrpc_pm_s2m_enable_rtc_wakeup_req_t;

typedef struct
{
    struct mrpc_resp_msg hdr;
} mrpc_pm_s2m_enable_rtc_wakeup_resp_t;
#endif
#endif

#endif //__MRPC_UTILS_S2M_API_MSG_H__
