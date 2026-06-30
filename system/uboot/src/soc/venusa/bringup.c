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
#if defined(CONFIG_BOOT_SECOND_STAGE) || defined(CONFIG_BOOT_EARLY_CLOCK_INIT)
    extern void BootClock_Init(void);

    BootClock_Init();
    __FENCE_I();
#endif
    __HAL_CRM_MTIME_CLK_ENABLE();
}

__boot_ramcode__ static void boot_soc_psram_ldo_prep(void)
{
    __HAL_PMU_AON_LDO_VMEM_ON();
    __HAL_PMU_AON_LDO_NORMAL_ON();
    __HAL_PMU_AON_LDO_VA_ON();
}

__boot_ramcode__ int boot_soc_psram_ctrl_init(void)
{
    boot_soc_psram_ldo_prep();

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
    /* UART0 TX 在 GPIOB_05（见 venusa HAL log_print.c UART0_TX_PIN_NUM=5），
     * 而非 GPIOB_04（那是 RX）。AON 域走 NORMAL(=6) 映射到普通域，core 域用
     * func 2，与 IOMuxManager_PinConfigure(PAD_B, 5, 2) 等价。配错引脚会导致
     * TX 脚从未接出 → 完全无早期 log。 */
    volatile uint32_t *aon_pb5 = &(IP_AON_IOMUX->REG_PAD_AON_GPIOB_05.all);
    *aon_pb5 = (*aon_pb5 & ~0x1fU) | 6U;
    volatile uint32_t *pb5 = &(IP_CORE_IOMUX->REG_PAD_GPIOB_05.all);
    *pb5 = (*pb5 & ~0x1fU) | 2U;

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
