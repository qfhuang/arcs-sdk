#include "unity.h"

#ifdef RUN_TEST
#undef RUN_TEST
#endif
#define RUN_TEST(TestFunc, TestLineNum) UnityDefaultTestRun(TestFunc, #TestFunc, TestLineNum)

#include <string.h>

#include "chip.h"

#define AON_WDT_DOMAIN_CTRL_RESET_DBB 0xcafee200u
#define AON_WDT_START_PROTECT_RELEASE 0xbadbee00u
#define AON_WDT_STOP_PROTECT_RELEASE  0xbabebeefu

AON_WDT_RegDef g_aon_wdt;

int boot_watchdog_init(void);
int boot_watchdog_feed(void);
int uboot_wdt_feed(void);

void setUp(void)
{
    memset(&g_aon_wdt, 0, sizeof(g_aon_wdt));
    g_aon_wdt.REG_AON_WDTTIMER_CTRL.bit.WDENABLED = 1u;
}

void tearDown(void)
{
}

void test_enabled_venusa_boot_watchdog_starts_aon_wdt_reset_only(void)
{
    TEST_ASSERT_EQUAL_INT(0, boot_watchdog_init());

    TEST_ASSERT_EQUAL_HEX32(AON_WDT_DOMAIN_CTRL_RESET_DBB, g_aon_wdt.REG_RESET_PMU_EN.all);
    TEST_ASSERT_TRUE(g_aon_wdt.REG_AONWDTTIMER_LOADVAL.all > 0u);
    TEST_ASSERT_EQUAL_UINT32(1u, g_aon_wdt.REG_AON_WDTTIMER_CTRL.bit.WDT_MODE);
    TEST_ASSERT_EQUAL_UINT32(0u, g_aon_wdt.REG_AON_WDTTIMER_CTRL.bit.WDT_INT_MASK);
    TEST_ASSERT_EQUAL_UINT32(1u, g_aon_wdt.REG_AON_WDTTIMER_CTRL.bit.RELOAD);
    TEST_ASSERT_EQUAL_UINT32(1u, g_aon_wdt.REG_AON_WDTTIMER_CTRL.bit.START);
    TEST_ASSERT_EQUAL_UINT32(0u, g_aon_wdt.REG_AON_WDT_IRQ_CLR.all);
}

void test_enabled_venusa_boot_watchdog_feed_reloads_aon_wdt(void)
{
    TEST_ASSERT_EQUAL_INT(0, boot_watchdog_feed());

    TEST_ASSERT_EQUAL_HEX32(AON_WDT_START_PROTECT_RELEASE, g_aon_wdt.REG_OTHER_PROTECT.all);
    TEST_ASSERT_EQUAL_UINT32(1u, g_aon_wdt.REG_AON_WDTTIMER_CTRL.bit.RELOAD);
}

void test_enabled_venusa_uboot_wdt_feed_reuses_boot_watchdog_feed(void)
{
    TEST_ASSERT_EQUAL_INT(0, uboot_wdt_feed());

    TEST_ASSERT_EQUAL_HEX32(AON_WDT_START_PROTECT_RELEASE, g_aon_wdt.REG_OTHER_PROTECT.all);
    TEST_ASSERT_EQUAL_UINT32(1u, g_aon_wdt.REG_AON_WDTTIMER_CTRL.bit.RELOAD);
}

int main(void)
{
    UnityBegin("system/uboot/test/boot_watchdog/test_boot_watchdog_venusa_enabled.c");
    RUN_TEST(test_enabled_venusa_boot_watchdog_starts_aon_wdt_reset_only, __LINE__);
    RUN_TEST(test_enabled_venusa_boot_watchdog_feed_reloads_aon_wdt, __LINE__);
    RUN_TEST(test_enabled_venusa_uboot_wdt_feed_reuses_boot_watchdog_feed, __LINE__);
    return UnityEnd();
}
