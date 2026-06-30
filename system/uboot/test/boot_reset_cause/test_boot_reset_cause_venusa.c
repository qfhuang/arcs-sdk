#include <unity.h>

#ifdef RUN_TEST
#undef RUN_TEST
#endif
#define RUN_TEST(TestFunc, TestLineNum) UnityDefaultTestRun(TestFunc, #TestFunc, TestLineNum)

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "chip.h"
#include "boot_config.h"
#include "boot_reset_cause.h"

AON_WDT_RegDef g_aon_wdt;

static uint32_t make_boot_info_raw(uint8_t reboot_cnt, uint8_t recover_reason, bool req, bool boot_wdt)
{
    union {
        struct boot_info info;
        uint32_t raw;
    } bits = {0};

    bits.info.reboot_cnt = reboot_cnt;
    bits.info.recover_reason = recover_reason;
    bits.info.req = req ? 1u : 0u;
    bits.info.boot_wdt = boot_wdt ? 1u : 0u;
    return bits.raw;
}

void setUp(void)
{
    memset(&g_aon_wdt, 0, sizeof(g_aon_wdt));
}

void tearDown(void)
{
}

void test_venusa_aon_wdt_reset_counts_as_app_watchdog_reboot(void)
{
    uint32_t raw = make_boot_info_raw(3u, RECOVER_REASON_NONE, false, false);
    g_aon_wdt.REG_AON_WDT_IRQ_CAUSE.bit.WDT_RESET_OCURRED = 1u;

    boot_reset_cause_apply(&raw, 0u);

    TEST_ASSERT_EQUAL_UINT32(make_boot_info_raw(4u, RECOVER_REASON_NONE, false, false), raw);
    TEST_ASSERT_EQUAL_UINT32(1u, g_aon_wdt.REG_AON_WDT_IRQ_CLR.all);
}

void test_venusa_plain_aon_reset_is_not_treated_as_watchdog(void)
{
    uint32_t raw = make_boot_info_raw(3u, RECOVER_REASON_NONE, false, false);

    boot_reset_cause_apply(&raw, 0u);

    TEST_ASSERT_EQUAL_UINT32(make_boot_info_raw(0u, RECOVER_REASON_NONE, false, false), raw);
    TEST_ASSERT_EQUAL_UINT32(0u, g_aon_wdt.REG_AON_WDT_IRQ_CLR.all);
}

void test_venusa_ignores_legacy_cp_wdt_boot_reset_bit(void)
{
    uint32_t raw = make_boot_info_raw(3u, RECOVER_REASON_NONE, false, false);

    boot_reset_cause_apply(&raw, 1u << PMU_RST_CP_WDT);

    TEST_ASSERT_EQUAL_UINT32(make_boot_info_raw(0u, RECOVER_REASON_NONE, false, false), raw);
}

int main(void)
{
    UnityBegin("system/uboot/test/boot_reset_cause/test_boot_reset_cause_venusa.c");
    RUN_TEST(test_venusa_aon_wdt_reset_counts_as_app_watchdog_reboot, __LINE__);
    RUN_TEST(test_venusa_plain_aon_reset_is_not_treated_as_watchdog, __LINE__);
    RUN_TEST(test_venusa_ignores_legacy_cp_wdt_boot_reset_bit, __LINE__);
    return UnityEnd();
}
