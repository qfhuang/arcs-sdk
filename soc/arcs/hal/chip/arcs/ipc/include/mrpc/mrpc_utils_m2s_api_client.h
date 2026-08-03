#ifndef __MRPC_UTILS_M2S_API_CLIENT_H__
#define __MRPC_UTILS_M2S_API_CLIENT_H__

int32_t pm_sync_config(pm_config_t * config);
#ifdef CONFIG_PM_CALENDAR

int32_t pm_disable_rtc_wakeup(void);

int32_t pm_enable_rtc_wakeup(uint32_t time_in_s);
#endif


#endif
