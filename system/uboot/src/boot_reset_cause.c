#include "boot_reset_cause.h"

#include <stdbool.h>

#include "boot_config.h"

#if defined(CONFIG_SOC_VENUSA) && (CONFIG_SOC_VENUSA == 1)
#include "chip.h"
#endif

#define __boot_ramcode__ __attribute__((section(".boot_f.ramcode")))

__boot_ramcode__ static bool boot_reset_cause_is_app_watchdog(uint32_t sysrst_status)
{
#if defined(CONFIG_SOC_VENUSA) && (CONFIG_SOC_VENUSA == 1)
    (void)sysrst_status;
    return IP_AON_WDT->REG_AON_WDT_IRQ_CAUSE.bit.WDT_RESET_OCURRED != 0u;
#else
    if ((sysrst_status & (1UL << PMU_RST_AP_SW_WDT)) != 0UL) {
        return true;
    }

    return false;
#endif
}

__boot_ramcode__ static bool boot_reset_cause_is_boot_watchdog(uint32_t sysrst_status)
{
#if defined(CONFIG_SOC_VENUSA) && (CONFIG_SOC_VENUSA == 1)
    (void)sysrst_status;
    return false;
#else
    return (sysrst_status & (1UL << PMU_RST_CP_WDT)) != 0UL;
#endif
}

__boot_ramcode__ static void boot_reset_cause_clear_app_watchdog(void)
{
#if defined(CONFIG_SOC_VENUSA) && (CONFIG_SOC_VENUSA == 1)
    IP_AON_WDT->REG_AON_WDT_IRQ_CLR.all = 1u;
#endif
}

__boot_ramcode__ void boot_reset_cause_apply(uint32_t *boot_info_raw, uint32_t sysrst_status)
{
    union {
        struct boot_info info;
        uint32_t raw;
    } bits = {0};

    if (boot_info_raw == NULL) {
        return;
    }

    bits.raw = *boot_info_raw;

    if (boot_reset_cause_is_boot_watchdog(sysrst_status)) {
        bits.info.req = 1u;
        bits.info.boot_wdt = 1u;
        *boot_info_raw = bits.raw;
        return;
    }

    bool app_watchdog = boot_reset_cause_is_app_watchdog(sysrst_status);
    if (!app_watchdog) {
        /* 非 WDT 复位（POR / 软复位 / 按键 reset / OTA reboot 等）：视为
         * "干净的重新开始"，把累积的 WDT 失败计数清零。避免低概率偶发
         * 卡死（比如一年崩 3 次）经年累积、突然某次卡死把 cnt 顶到 MAX
         * 进 recovery，让用户看着像"莫名其妙突然进 recovery"。
         *
         * 真正"连续 WDT 卡死"的场景下，两次 AP-WDT 复位之间根本插不进
         * 一次非-WDT 复位，cnt 仍然单调累加，5 次连发依然能命中 recovery。
         *
         * 守门 `cnt > 0`：cnt 已经是 0 时不改写 raw，配合 boot.c 的
         * diff-skip 保证正常零累积冷启零 put_raw、零 flush、零 flash IO。 */
        if (bits.info.reboot_cnt > 0u) {
            bits.info.reboot_cnt = 0u;
            *boot_info_raw = bits.raw;
        }
        return;
    }

    boot_reset_cause_clear_app_watchdog();

    bits.info.reboot_cnt++;
    if (bits.info.reboot_cnt < BOOT_RECOVERY_REQUEST_MAX_COUNT) {
        *boot_info_raw = bits.raw;
        return;
    }

    bits.info.reboot_cnt = 0u;
    bits.info.recover_reason = RECOVER_REASON_AP_WDT_TIMEOUT;
    bits.info.req = 1u;
    *boot_info_raw = bits.raw;
}
