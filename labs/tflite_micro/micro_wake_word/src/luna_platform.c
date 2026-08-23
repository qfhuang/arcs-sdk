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

void luna_platform_configure_tensor_arena(void *address, size_t size)
{
#ifdef CONFIG_SOC_ARCS
    device_region_enable((uint32_t)(uintptr_t)address, (uint32_t)size);
#else
    (void)address;
    (void)size;
#endif
}

void luna_platform_init(void)
{
    __HAL_CRM_LUNA_CLK_ENABLE();
#ifdef CONFIG_SOC_ARCS
    enable_GINT();
#endif
    luna_init();
}
