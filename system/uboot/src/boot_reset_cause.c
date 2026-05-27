#include "boot_reset_cause.h"

#include "boot_config.h"

#define __boot_ramcode__ __attribute__((section(".boot_f.ramcode")))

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

    if ((sysrst_status & (1UL << PMU_RST_CP_WDT)) != 0UL) {
        bits.info.req = 1u;
        bits.info.boot_wdt = 1u;
        *boot_info_raw = bits.raw;
        return;
    }

    if ((sysrst_status & (1UL << PMU_RST_AP_SW_WDT)) == 0UL) {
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
