#include <stdarg.h>
#include <stdint.h>

#include "chip.h"
#include "ClockManager.h"
#include "PowerManager.h"
#include "PSRAMUnified.h"

#include "soc/boot_soc.h"

__attribute__((weak)) uint32_t cloglvl = 0;
__attribute__((weak)) void logDbg(const char *fmt, ...)
{
    (void)fmt;
}

#define __boot_ramcode__ __attribute__((section(".boot_f.ramcode")))

__boot_ramcode__ void boot_soc_clock_init(void)
{
    extern void BootClock_Init(void);

    BootClock_Init();
    __FENCE_I();
    __HAL_CRM_MTIME_CLK_ENABLE();
}

__boot_ramcode__ int boot_soc_psram_ctrl_init(void)
{
    __HAL_PMU_AON_LDO_VMEM_ON();

    uint32_t write_delay = 0x40;
    uint32_t read_delay = 0x30;
    __psram_unified_init_t init_para = {
        .die_type = __psram_unified_die_any,
        .search = 0,
        .read_delay = &read_delay,
        .write_delay = &write_delay,
        .fifo0_master = __psram_unified_ahb_master_luna_dat,
        .fifo1_master = __psram_unified_ahb_master_gpdma2d_m0,
        .fifo2_master = __psram_unified_ahb_master_gpdma2d_m1,
        .fifo0_enable = 1,
        .fifo1_enable = 1,
        .fifo2_enable = 1,
    };
    return (int)PSRAMUnified_Initialize(&init_para);
}

__boot_ramcode__ void boot_soc_console_uart_pinmux(void)
{
    volatile uint32_t *aon_pb4 = &(IP_AON_IOMUX->REG_PAD_AON_GPIOB_04.all);
    *aon_pb4 = (*aon_pb4 & ~0x1fU) | 6U;
    volatile uint32_t *pb4 = &(IP_CORE_IOMUX->REG_PAD_GPIOB_04.all);
    *pb4 = (*pb4 & ~0x1fU) | 2U;

    HAL_CRM_SetUart0ClkSrc(CRM_IpSrcCORE24M);
}

__boot_ramcode__ void boot_soc_start_cp(uint32_t entry)
{
    IP_CMN_SYSCFG->REG_SW_RESET_CFG1.all = 0xCAFE000A;
    IP_CMN_SYSCFG->REG_N300_CORE1_RST_ADDR.all = entry;
    __RWMB();
    IP_CMN_SYSCFG->REG_SW_RESET_CORE1.all = 0xCAFE000A;
    __RWMB();
    IP_CMN_SYSCFG->REG_SW_RESET_CFG1.all = 0xCAFE000B;
}

__boot_ramcode__ void boot_soc_reset_route_init(void)
{
}

__boot_ramcode__ void boot_soc_irq_residue_clear(void)
{
}
