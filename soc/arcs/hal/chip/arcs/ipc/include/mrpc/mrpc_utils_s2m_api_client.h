#ifndef __MRPC_UTILS_S2M_API_CLIENT_H__
#define __MRPC_UTILS_S2M_API_CLIENT_H__

#include "pm.h"

int ls_read_temp_voltage(float * vout);

int8_t ls_get_mac_from_nvs(uint8_t mac_addr[6]);

int8_t ls_get_mac_customized(uint8_t mac_addr[6]);

#if CONFIG_PM
int32_t pm_s2m_sync_config(pm_config_t * config);
#ifdef CONFIG_PM_CALENDAR
int32_t pm_s2m_disable_rtc_wakeup(void);
int32_t pm_s2m_enable_rtc_wakeup(uint32_t time_in_s);
#endif
#endif

#endif
