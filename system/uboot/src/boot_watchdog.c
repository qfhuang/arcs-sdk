#include "stdint.h"

#if defined(CONFIG_BOOT_WDT) && (CONFIG_BOOT_WDT == 1)

#include "chip.h"
#include "Driver_WDT.h"
#include "PowerManager.h"
#include "stdio.h"

#if defined(CONFIG_SOC_VENUSA) && (CONFIG_SOC_VENUSA == 1)
#include "boot_venusa_aon_wdt.h"

int boot_watchdog_init(void)
{
    return boot_venusa_aon_wdt_start(BOOT_VENUSA_AON_WDT_DEFAULT_LOAD);
}

__attribute__((section(".boot_f.ramcode"))) int boot_watchdog_feed(void)
{
    return boot_venusa_aon_wdt_feed();
}

int uboot_wdt_feed(void)
{
    return boot_watchdog_feed();
}

#else

/* WDT ISR 只关 IRQ + 兜底软复位。复位原因由硬件 SYSRST_STATUS latch，
 * boot_reset_cause_apply 之后再读出来写 boot_info，所以这里不在 IRQ
 * context 碰任何持久化存储 */
static void boot_watchdog_handler(void)
{
    ECLIC_DisableIRQ(IRQ_AP_WDT_VECTOR);
    printf("boot_watchdog_handler\n");
    __HAL_PMU_WholeChip_RST_ENABLE();
}

int boot_watchdog_init(void)
{
    uint8_t clk_src = hal_driver_wdt_clk_src_32k;
    uint8_t int_time = hal_driver_wdt_int_time_15;
    uint8_t rst_time = hal_driver_wdt_rst_time_14;
    uint32_t cfg = 0;

    cfg = __RV_INSERT_FIELD(cfg, WDT_CTRL_CLKSEL_Msk, clk_src);
    cfg = __RV_INSERT_FIELD(cfg, WDT_CTRL_INTTIME_Msk, int_time);
    cfg = __RV_INSERT_FIELD(cfg, WDT_CTRL_RSTTIME_Msk, rst_time);

    cfg = __RV_INSERT_FIELD(cfg, WDT_CTRL_RSTEN_Msk, 0x1);
    cfg = __RV_INSERT_FIELD(cfg, WDT_CTRL_INTEN_Msk, 0x1);
    cfg = __RV_INSERT_FIELD(cfg, WDT_CTRL_EN_Msk, 0x1);

    WDT_RegDef *wdt_hw = (WDT_RegDef *)IP_CP_WDT;
    wdt_hw->REG_WREN.all = 0x5AA5;
    wdt_hw->REG_CTRL.all = cfg;

    register_ISR(IRQ_AP_WDT_VECTOR, boot_watchdog_handler, NULL);
    ECLIC_EnableIRQ(IRQ_AP_WDT_VECTOR);
    return 0;
}

__attribute__((section(".boot_f.ramcode"))) int boot_watchdog_feed(void)
{
    WDT_RegDef *wdt_hw = (WDT_RegDef *)IP_CP_WDT;
    wdt_hw->REG_WREN.all = 0x5AA5;
    wdt_hw->REG_RESTART.all = 0xCAFE;
    return 0;
}

/* boot 走 CP_WDT，app 的 uboot_wdt_api 走 AP_WDT，两套硬件实例。
 * 同时被两边 link 的组件统一调 uboot_wdt_feed，这里转发到正确的 wdt */
int uboot_wdt_feed(void)
{
    return boot_watchdog_feed();
}

#endif /* CONFIG_SOC_VENUSA */

#else /* CONFIG_BOOT_WDT 未启用：提供空桩，满足众多 boot_watchdog_feed 调用点 */

int boot_watchdog_init(void)
{
    return 0;
}

__attribute__((section(".boot_f.ramcode"))) int boot_watchdog_feed(void)
{
    return 0;
}

int uboot_wdt_feed(void)
{
    return 0;
}

#endif /* CONFIG_BOOT_WDT */
