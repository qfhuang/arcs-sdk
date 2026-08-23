/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "luna_platform.h"

#include "ClockManager.h"

#ifdef CONFIG_SOC_ARCS
#include "arcs_ap.h"
#include "cache.h"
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
    HAL_FlushDCache();
    HAL_DisableDCache();
    enable_GINT();
#endif
    luna_init();
}
