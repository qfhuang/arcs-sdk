#include "unity.h"

#ifdef RUN_TEST
#undef RUN_TEST
#endif
#define RUN_TEST(TestFunc, TestLineNum) UnityDefaultTestRun(TestFunc, #TestFunc, TestLineNum)

#include <string.h>

#include "chip.h"

AON_WDT_RegDef g_aon_wdt;

int boot_watchdog_init(void);
int boot_watchdog_feed(void);
int uboot_wdt_feed(void);

void setUp(void)
{
    memset(&g_aon_wdt, 0, sizeof(g_aon_wdt));
}

void tearDown(void)
{
}

void test_disabled_boot_watchdog_leaves_aon_wdt_untouched(void)
{
    TEST_ASSERT_EQUAL_INT(0, boot_watchdog_init());
    TEST_ASSERT_EQUAL_INT(0, boot_watchdog_feed());
    TEST_ASSERT_EQUAL_INT(0, uboot_wdt_feed());

    TEST_ASSERT_EQUAL_HEX32(0u, g_aon_wdt.REG_AON_WDTTIMER_CTRL.all);
    TEST_ASSERT_EQUAL_HEX32(0u, g_aon_wdt.REG_AONWDTTIMER_LOADVAL.all);
    TEST_ASSERT_EQUAL_HEX32(0u, g_aon_wdt.REG_OTHER_PROTECT.all);
}

int main(void)
{
    UnityBegin("system/uboot/test/boot_watchdog/test_boot_watchdog_disabled.c");
    RUN_TEST(test_disabled_boot_watchdog_leaves_aon_wdt_untouched, __LINE__);
    return UnityEnd();
}
