include(hal.cmake)

enable_language(ASM)

# 透传 hartid 给 startup.S, 它会被嵌入 image header reserved[0]。
# CONFIG_HARTID 必须由 Kconfig 体系显式提供 (SoC defconfig 或工程 prj.conf),
# cmake 不提供 fallback, 避免悄无声息地编出错核 image。
if(NOT DEFINED CONFIG_HARTID)
    message(FATAL_ERROR "CONFIG_HARTID is not defined. Set it in SoC defconfig or prj.conf (0=AP, 1=CP).")
endif()
listenai_compile_definitions(-DBOOT_HARTID=${CONFIG_HARTID})

listenai_library_named(startup)

listenai_library_sources(
    startup.S
    soc.c
    freertos_hook.c
    sys_reset_reason.c
)

listenai_compile_definitions_ifdef(CONFIG_MODULE_FREERTOS CFG_RTOS=1 IC_USE_RTOS=1)

listenai_include_directories(
    ${CMAKE_CURRENT_SOURCE_DIR}
)

# Use common linker script template driven by Kconfig memory settings
listenai_set_linker_script(${ARCS_SDK_BASE}/soc/common/system.ld)

# The VENUSA SPI flash HAL marks flash operation code as .ramcode, but GCC can
# still emit switch jump tables/const data in .rodata. Keep those in SRAM too.
listenai_code_relocate(FILES spiflash.c LOCATION SRAM_RODATA)
