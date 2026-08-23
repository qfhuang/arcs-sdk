#include "luna_platform.h"
#include "ClockManager.h"
#ifdef CONFIG_SOC_ARCS
#include "arcs_ap.h"
#include "sysutils.h"
#endif
#ifdef CLOGD
#undef CLOGD
#endif
#include "luna/luna.h"
void luna_platform_init(void)
{
    __HAL_CRM_LUNA_CLK_ENABLE();
#ifdef CONFIG_SOC_ARCS
    enable_GINT();
#endif
    luna_init();
}

uint32_t luna_platform_clock_hz(void)
{
    return CRM_GetLunaFreq();
}
