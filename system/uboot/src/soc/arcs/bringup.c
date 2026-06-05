#include <stdint.h>

#include "chip.h"
#include "ClockManager.h"

#include "soc/boot_soc.h"

#define __boot_ramcode__ __attribute__((section(".boot_f.ramcode")))

__boot_ramcode__ void boot_soc_clock_init(void)
{
    BootClock_Init();
    SystemCoreClock = CRM_GetSrcFreq(CRM_IpSrcCoreClk);
}

__boot_ramcode__ int boot_soc_psram_ctrl_init(void)
{
    extern int32_t PSRAM_Initialize(uint32_t *read_delay, uint32_t *write_delay, uint8_t search);
    uint32_t rdly = 18;
    uint32_t wdly = 22;
    return (int)PSRAM_Initialize(&rdly, &wdly, 1);
}

__boot_ramcode__ void boot_soc_console_uart_pinmux(void)
{
    volatile uint32_t *pa3 = &(IP_CMN_IOMUX->REG_PAD_GPIOA_00.all) + 3;
    *pa3 = (*pa3 & ~0x1fU) | 2U;
}

__boot_ramcode__ void boot_soc_start_cp(uint32_t entry)
{
    IP_CMN_SYS->REG_N300_CP_RST_ADDR.all = entry;
    IP_SYSCTRL->REG_SW_RESET_CP1.bit.CMNSW2CP_RST_EN = 1;
    IP_SYSCTRL->REG_SW_RESET_CP0.all = 0xCAFE000A;
}

__boot_ramcode__ void boot_soc_reset_route_init(void)
{
    IP_AP_CFG->REG_SW_RESET.bit.APWDT2APSOC_RST_EN = 1;
    IP_AP_CFG->REG_SW_RESET.bit.APWDT2AP_RST_EN = 1;

    IP_SYSCTRL->REG_SW_RESET_CP1.bit.AP2SOC_RST_CMN_EN = 1;
    IP_SYSCTRL->REG_SW_RESET_CP1.bit.CMNWDT2CMN_RST_EN = 1;
    IP_SYSCTRL->REG_SW_RESET_CP1.bit.CMNWDT2CP_RST_EN = 1;
    IP_SYSCTRL->REG_SW_RESET_CP1.bit.CMNWDT2AP_RST_EN = 1;
}

__boot_ramcode__ void boot_soc_irq_residue_clear(void)
{
    IP_GPIOA->REG_INTREN.all = 0;
    IP_GPIOB->REG_INTREN.all = 0;

    for (int i = 0; i < SOC_INT_MAX; i++) {
        ECLIC_DisableIRQ((IRQn_Type)i);
    }
}
