#include "unity.h"

#ifdef RUN_TEST
#undef RUN_TEST
#endif
#define RUN_TEST(TestFunc, TestLineNum) UnityDefaultTestRun(TestFunc, #TestFunc, TestLineNum)

#include <string.h>

#include "chip.h"
#include "uboot_wdt_api.h"

#define AON_WDT_DOMAIN_CTRL_RESET_DBB 0xcafee200u
#define AON_WDT_START_PROTECT_RELEASE 0xbadbee00u
#define AON_WDT_STOP_PROTECT_RELEASE  0xbabebeefu
#define AON_WDT_STOP_PROTECT_LOCK     0xdeadfaceu

AON_WDT_RegDef g_aon_wdt;

void setUp(void)
{
    memset(&g_aon_wdt, 0, sizeof(g_aon_wdt));
    g_aon_wdt.REG_AON_WDTTIMER_CTRL.bit.WDENABLED = 1u;
}

void tearDown(void)
{
}

void test_venusa_enable_starts_aon_wdt_for_app_feed_contract(void)
{
    TEST_ASSERT_EQUAL_INT(0, uboot_wdt_enable());

    TEST_ASSERT_EQUAL_HEX32(AON_WDT_DOMAIN_CTRL_RESET_DBB, g_aon_wdt.REG_RESET_PMU_EN.all);
    TEST_ASSERT_EQUAL_UINT32(1u, g_aon_wdt.REG_AON_WDTTIMER_CTRL.bit.WDT_MODE);
    TEST_ASSERT_EQUAL_UINT32(1u, g_aon_wdt.REG_AON_WDTTIMER_CTRL.bit.RELOAD);
    TEST_ASSERT_EQUAL_UINT32(1u, g_aon_wdt.REG_AON_WDTTIMER_CTRL.bit.START);
    TEST_ASSERT_EQUAL_HEX32(1u << 17, g_aon_wdt.REG_AONWDTTIMER_LOADVAL.all);
    TEST_ASSERT_EQUAL_UINT32(0u, g_aon_wdt.REG_AON_WDT_IRQ_CLR.all);
}

void test_venusa_set_timeout_maps_wdt_index_to_aon_load_ticks(void)
{
    TEST_ASSERT_EQUAL_INT(0, uboot_wdt_set_timeout(2u, 1u));

    TEST_ASSERT_EQUAL_HEX32(1u << 10, g_aon_wdt.REG_AONWDTTIMER_LOADVAL.all);
    TEST_ASSERT_EQUAL_HEX32(AON_WDT_START_PROTECT_RELEASE, g_aon_wdt.REG_OTHER_PROTECT.all);
    TEST_ASSERT_EQUAL_UINT32(1u, g_aon_wdt.REG_AON_WDTTIMER_CTRL.bit.RELOAD);
}

void test_venusa_feed_reloads_aon_wdt(void)
{
    TEST_ASSERT_EQUAL_INT(0, uboot_wdt_feed());

    TEST_ASSERT_EQUAL_HEX32(AON_WDT_START_PROTECT_RELEASE, g_aon_wdt.REG_OTHER_PROTECT.all);
    TEST_ASSERT_EQUAL_UINT32(1u, g_aon_wdt.REG_AON_WDTTIMER_CTRL.bit.RELOAD);
}

void test_venusa_disable_stops_aon_wdt(void)
{
    g_aon_wdt.REG_AON_WDTTIMER_CTRL.bit.WDENABLED = 0u;

    TEST_ASSERT_EQUAL_INT(0, uboot_wdt_disable());

    TEST_ASSERT_EQUAL_HEX32(AON_WDT_STOP_PROTECT_LOCK, g_aon_wdt.REG_STOP_PROTECT.all);
    TEST_ASSERT_EQUAL_UINT32(1u, g_aon_wdt.REG_AON_WDTTIMER_CTRL.bit.STOP);
}

int main(void)
{
    UnityBegin("system/uboot/test/uboot_wdt_api/test_uboot_wdt_api_venusa.c");
    RUN_TEST(test_venusa_enable_starts_aon_wdt_for_app_feed_contract, __LINE__);
    RUN_TEST(test_venusa_set_timeout_maps_wdt_index_to_aon_load_ticks, __LINE__);
    RUN_TEST(test_venusa_feed_reloads_aon_wdt, __LINE__);
    RUN_TEST(test_venusa_disable_stops_aon_wdt, __LINE__);
    return UnityEnd();
}
