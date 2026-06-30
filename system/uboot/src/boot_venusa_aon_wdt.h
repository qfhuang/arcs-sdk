#ifndef BOOT_VENUSA_AON_WDT_H_
#define BOOT_VENUSA_AON_WDT_H_

#include <stdint.h>

#define BOOT_VENUSA_AON_WDT_DEFAULT_LOAD (1u << 17)

#define BOOT_VENUSA_AON_WDT_LOAD_MASK              0x00FFFFFFu
#define BOOT_VENUSA_AON_WDT_DOMAIN_CTRL_RESET_DBB 0xcafee200u
#define BOOT_VENUSA_AON_WDT_STOP_PROTECT_LOCK     0xDEADFACEu
#define BOOT_VENUSA_AON_WDT_STOP_PROTECT_RELEASE  0xBABEBEEFu
#define BOOT_VENUSA_AON_WDT_START_PROTECT_LOCK    0xBADBEE01u
#define BOOT_VENUSA_AON_WDT_START_PROTECT_RELEASE 0xBADBEE00u

#define BOOT_VENUSA_AON_WDT_CTRL_START_Msk          0x001u
#define BOOT_VENUSA_AON_WDT_CTRL_WDT_INT_MASK_Msk   0x002u
#define BOOT_VENUSA_AON_WDT_CTRL_STOP_Msk           0x004u
#define BOOT_VENUSA_AON_WDT_CTRL_WDT_MODE_Msk       0x008u
#define BOOT_VENUSA_AON_WDT_CTRL_RELOAD_Msk         0x010u
#define BOOT_VENUSA_AON_WDT_CTRL_WDENABLED_Msk      0x020u
#define BOOT_VENUSA_AON_WDT_CTRL_START_PROTECTED_Msk 0x040u
#define BOOT_VENUSA_AON_WDT_CTRL_STOP_PROTECTED_Msk  0x080u
#define BOOT_VENUSA_AON_WDT_CTRL_LOAD_PROTECTED_Msk  0x100u

#define BOOT_VENUSA_AON_WDT_WAIT_POLLS 100000u

#define BOOT_VENUSA_AON_WDT_INLINE static inline __attribute__((always_inline))

BOOT_VENUSA_AON_WDT_INLINE int boot_venusa_aon_wdt_wait_clear(uint32_t mask)
{
    for (uint32_t i = 0; i < BOOT_VENUSA_AON_WDT_WAIT_POLLS; i++) {
        if ((IP_AON_WDT->REG_AON_WDTTIMER_CTRL.all & mask) == 0u) {
            return 0;
        }
    }
    return -1;
}

BOOT_VENUSA_AON_WDT_INLINE int boot_venusa_aon_wdt_wait_set(uint32_t mask)
{
    for (uint32_t i = 0; i < BOOT_VENUSA_AON_WDT_WAIT_POLLS; i++) {
        if ((IP_AON_WDT->REG_AON_WDTTIMER_CTRL.all & mask) == mask) {
            return 0;
        }
    }
    return -1;
}

BOOT_VENUSA_AON_WDT_INLINE int boot_venusa_aon_wdt_unlock_start_load(void)
{
    IP_AON_WDT->REG_OTHER_PROTECT.all = BOOT_VENUSA_AON_WDT_START_PROTECT_RELEASE;
    return boot_venusa_aon_wdt_wait_clear(BOOT_VENUSA_AON_WDT_CTRL_START_PROTECTED_Msk |
                                          BOOT_VENUSA_AON_WDT_CTRL_LOAD_PROTECTED_Msk);
}

BOOT_VENUSA_AON_WDT_INLINE int boot_venusa_aon_wdt_unlock_stop(void)
{
    IP_AON_WDT->REG_STOP_PROTECT.all = BOOT_VENUSA_AON_WDT_STOP_PROTECT_RELEASE;
    return boot_venusa_aon_wdt_wait_clear(BOOT_VENUSA_AON_WDT_CTRL_STOP_PROTECTED_Msk);
}

BOOT_VENUSA_AON_WDT_INLINE uint32_t boot_venusa_aon_wdt_load_from_index(uint8_t int_time)
{
    static const uint8_t exp_by_index[16] = {
        6u, 8u, 10u, 11u, 12u, 13u, 14u, 15u,
        17u, 19u, 21u, 23u, 25u, 27u, 29u, 31u,
    };
    uint8_t exp = exp_by_index[int_time & 0x0fu];

    if (exp >= 24u) {
        return BOOT_VENUSA_AON_WDT_LOAD_MASK;
    }
    return 1u << exp;
}

BOOT_VENUSA_AON_WDT_INLINE int boot_venusa_aon_wdt_set_load(uint32_t load_value)
{
    if (boot_venusa_aon_wdt_unlock_start_load() != 0) {
        return -1;
    }

    if (load_value == 0u) {
        load_value = 1u;
    }
    IP_AON_WDT->REG_AONWDTTIMER_LOADVAL.all = load_value & BOOT_VENUSA_AON_WDT_LOAD_MASK;
    IP_AON_WDT->REG_AON_WDTTIMER_CTRL.bit.RELOAD = 1u;
    return 0;
}

BOOT_VENUSA_AON_WDT_INLINE int boot_venusa_aon_wdt_feed(void)
{
    if (boot_venusa_aon_wdt_unlock_start_load() != 0) {
        return -1;
    }

    IP_AON_WDT->REG_AON_WDTTIMER_CTRL.bit.RELOAD = 1u;
    return 0;
}

BOOT_VENUSA_AON_WDT_INLINE int boot_venusa_aon_wdt_start(uint32_t load_value)
{
    if (boot_venusa_aon_wdt_set_load(load_value) != 0) {
        return -1;
    }

    IP_AON_WDT->REG_RESET_PMU_EN.all = BOOT_VENUSA_AON_WDT_DOMAIN_CTRL_RESET_DBB;
    IP_AON_WDT->REG_AON_WDTTIMER_CTRL.bit.WDT_INT_MASK = 0u;
    IP_AON_WDT->REG_AON_WDTTIMER_CTRL.bit.WDT_MODE = 1u;
    IP_AON_WDT->REG_AON_WDTTIMER_CTRL.bit.START = 1u;

    if (boot_venusa_aon_wdt_wait_set(BOOT_VENUSA_AON_WDT_CTRL_WDENABLED_Msk) != 0) {
        return -1;
    }

    IP_AON_WDT->REG_OTHER_PROTECT.all = BOOT_VENUSA_AON_WDT_START_PROTECT_LOCK;
    return 0;
}

BOOT_VENUSA_AON_WDT_INLINE int boot_venusa_aon_wdt_stop(void)
{
    if (boot_venusa_aon_wdt_unlock_stop() != 0) {
        return -1;
    }

    IP_AON_WDT->REG_AON_WDTTIMER_CTRL.bit.STOP = 1u;
    if (boot_venusa_aon_wdt_wait_clear(BOOT_VENUSA_AON_WDT_CTRL_WDENABLED_Msk) != 0) {
        return -1;
    }

    IP_AON_WDT->REG_STOP_PROTECT.all = BOOT_VENUSA_AON_WDT_STOP_PROTECT_LOCK;
    return 0;
}

#endif /* BOOT_VENUSA_AON_WDT_H_ */
