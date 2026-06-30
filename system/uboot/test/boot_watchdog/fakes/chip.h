#ifndef BOOT_WATCHDOG_TEST_CHIP_H_
#define BOOT_WATCHDOG_TEST_CHIP_H_

#include <stdint.h>

#define __RV_INSERT_FIELD(reg, mask, value) \
    (((reg) & ~(uint32_t)(mask)) | (((uint32_t)(value) << __builtin_ctz((uint32_t)(mask))) & (uint32_t)(mask)))

#define IRQ_AP_WDT_VECTOR 36u
#define IRQ_AON_WDT_VECTOR 65u
#define PMU_RST_AON 1u

typedef union {
    volatile uint32_t all;
    struct {
        volatile uint32_t START : 1;
        volatile uint32_t WDT_INT_MASK : 1;
        volatile uint32_t STOP : 1;
        volatile uint32_t WDT_MODE : 1;
        volatile uint32_t RELOAD : 1;
        volatile uint32_t WDENABLED : 1;
        volatile uint32_t START_PROTECTED : 1;
        volatile uint32_t STOP_PROTECTED : 1;
        volatile uint32_t LOAD_PROTECTED : 1;
        volatile uint32_t RESERVED : 23;
    } bit;
} AON_WDT_CTRL_Reg;

typedef union { volatile uint32_t all; } AON_WDT_U32_Reg;

typedef union {
    volatile uint32_t all;
    struct {
        volatile uint32_t AONWDT_IRQ_CAUSE : 1;
        volatile uint32_t RESERVED0 : 15;
        volatile uint32_t WDT_WAKEUP_STATUS : 1;
        volatile uint32_t WDT_RESET_OCURRED : 1;
        volatile uint32_t RESERVED1 : 14;
    } bit;
} AON_WDT_IRQ_CAUSE_Reg;

typedef struct {
    AON_WDT_CTRL_Reg REG_AON_WDTTIMER_CTRL;
    AON_WDT_U32_Reg REG_STOP_PROTECT;
    AON_WDT_U32_Reg REG_OTHER_PROTECT;
    AON_WDT_U32_Reg REG_RESET_PMU_EN;
    AON_WDT_U32_Reg REG_AONWDTTIMER_LOADVAL;
    AON_WDT_U32_Reg REG_AON_WDT_IRQ_CLR;
    AON_WDT_IRQ_CAUSE_Reg REG_AON_WDT_IRQ_CAUSE;
} AON_WDT_RegDef;

extern AON_WDT_RegDef g_aon_wdt;
#define IP_AON_WDT (&g_aon_wdt)

#endif /* BOOT_WATCHDOG_TEST_CHIP_H_ */
