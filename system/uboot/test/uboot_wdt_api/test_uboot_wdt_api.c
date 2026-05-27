#include "unity.h"

#ifdef RUN_TEST
#undef RUN_TEST
#endif
#define RUN_TEST(TestFunc, TestLineNum) UnityDefaultTestRun(TestFunc, #TestFunc, TestLineNum)

#include <stdint.h>

#include "uboot_wdt_api.h"

#define UBOOT_WDT_ENABLE_CTRL_VALUE 0x78Du

static uint32_t g_wren;
static uint32_t g_ctrl;
static uint32_t g_restart;

volatile uint32_t *uboot_wdt_api_wren_reg(void)
{
    return &g_wren;
}

volatile uint32_t *uboot_wdt_api_ctrl_reg(void)
{
    return &g_ctrl;
}

volatile uint32_t *uboot_wdt_api_restart_reg(void)
{
    return &g_restart;
}

void setUp(void)
{
    g_wren = 0;
    g_ctrl = 0;
    g_restart = 0;
}

void tearDown(void)
{
}

void test_enable_writes_watchdog_unlock_and_default_ctrl_value(void)
{
    TEST_ASSERT_EQUAL_INT(0, uboot_wdt_enable());
    TEST_ASSERT_EQUAL_UINT32(0x5AA5u, g_wren);
    TEST_ASSERT_EQUAL_UINT32(UBOOT_WDT_ENABLE_CTRL_VALUE, g_ctrl);
}

void test_disable_clears_watchdog_enable_bit(void)
{
    g_ctrl = UBOOT_WDT_ENABLE_CTRL_VALUE;

    TEST_ASSERT_EQUAL_INT(0, uboot_wdt_disable());
    TEST_ASSERT_EQUAL_UINT32(0x5AA5u, g_wren);
    TEST_ASSERT_EQUAL_UINT32(UBOOT_WDT_ENABLE_CTRL_VALUE & ~0x1u, g_ctrl);
}

void test_feed_writes_watchdog_unlock_and_restart_magic(void)
{
    TEST_ASSERT_EQUAL_INT(0, uboot_wdt_feed());
    TEST_ASSERT_EQUAL_UINT32(0x5AA5u, g_wren);
    TEST_ASSERT_EQUAL_UINT32(0xCAFEu, g_restart);
}

void test_set_timeout_replaces_time_fields_and_preserves_enable_bits(void)
{
    /* 起始态：enable 默认值（INTTIME=8/RSTTIME=7/INTEN/RSTEN/EN）。 */
    g_ctrl = UBOOT_WDT_ENABLE_CTRL_VALUE;

    /* 把 INTTIME 换到 5、RSTTIME 换到 3。 */
    TEST_ASSERT_EQUAL_INT(0, uboot_wdt_set_timeout(5u, 3u));
    TEST_ASSERT_EQUAL_UINT32(0x5AA5u, g_wren);

    /* 期望字段：INTTIME=5(<<4)=0x50, RSTTIME=3(<<8)=0x300, 其它位保留。
     * INTTIME 是 4 bit (mask 0xF0), RSTTIME 是 3 bit (mask 0x700)。 */
    uint32_t expected = (UBOOT_WDT_ENABLE_CTRL_VALUE & ~((0xFu << 4) | (0x7u << 8)))
                        | (5u << 4) | (3u << 8);
    TEST_ASSERT_EQUAL_UINT32(expected, g_ctrl);
}

void test_set_timeout_clamps_to_field_width(void)
{
    g_ctrl = 0u;

    /* 传入超过字段宽度的值，验证 INTTIME 截到低 4 bit、RSTTIME 截到低 3 bit。 */
    TEST_ASSERT_EQUAL_INT(0, uboot_wdt_set_timeout(0xFFu, 0xF0u));

    uint32_t expected = ((0xFFu & 0xFu) << 4) | ((0xF0u & 0x7u) << 8);
    TEST_ASSERT_EQUAL_UINT32(expected, g_ctrl);
}

int main(void)
{
    UnityBegin("system/uboot/test/uboot_wdt_api/test_uboot_wdt_api.c");

    RUN_TEST(test_enable_writes_watchdog_unlock_and_default_ctrl_value, __LINE__);
    RUN_TEST(test_disable_clears_watchdog_enable_bit, __LINE__);
    RUN_TEST(test_feed_writes_watchdog_unlock_and_restart_magic, __LINE__);
    RUN_TEST(test_set_timeout_replaces_time_fields_and_preserves_enable_bits, __LINE__);
    RUN_TEST(test_set_timeout_clamps_to_field_width, __LINE__);

    return UnityEnd();
}
