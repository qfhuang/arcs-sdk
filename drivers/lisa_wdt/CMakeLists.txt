# LISA WDT Driver
#
# Copyright (c) 2025, LISTENAI
# SPDX-License-Identifier: Apache-2.0

if(CONFIG_LISA_WDT)

listenai_psram_library_named(lisa_wdt)

listenai_library_sources_ifdef(CONFIG_SOC_ARCS   lisa_wdt_arcs.c)
listenai_library_sources_ifdef(CONFIG_SOC_VENUSA lisa_wdt_venusa.c)

# AON 看门狗是 ARCS 上与 wdt0 并存的第二个设备（wdt_aon），按需编入。
listenai_library_sources_ifdef(CONFIG_LISA_WDT_ARCS_AON lisa_wdt_arcs_aon.c)

listenai_include_directories(.)

endif() # CONFIG_LISA_WDT
